/*
 * libFuzzer target: output from a hostile server, as the terminal gets it.
 * Built and run by test/fuzz.sh, with AddressSanitizer and UBSan.
 *
 * The input is what the server sends. The first byte picks the size the
 * terminal starts at (one per font). After that, wherever the two bytes
 * 0xff 0xfe appear, the next byte is something the Tab5 does instead of
 * server output: a font change, the end of a session, scrolling back, a key,
 * a look at the screen as the drawing task takes it, or only a break between
 * two reads from the network. 0xfe and 0xff are never part of UTF-8, so
 * nothing a real program would show is lost by giving them this job.
 * test/libfuzzer/corpus/term/ has examples, made from known() in test/fuzz.c.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "render.h"

// term.c keeps its state in static variables. Included here, so that every
// input can start from a new terminal: libFuzzer can then repeat a crash
// from its input alone, which it couldn't if one input changed the next.
// Its only calloc() is the 1.5 MB history: one block for the whole run, as
// getting and clearing a new one took most of the time of each input.
static void *history_block(size_t n, size_t size);
#define calloc history_block
#include "../../main/term.c"
#undef calloc

static void *history_block(size_t n, size_t size)
{
    static void *block;
    static size_t have;
    if (!block) block = malloc(have = n * size);
    if (n * size != have) __builtin_trap(); // term.c changed: look here again
    memset(block, 0, have);
    return block;
}

#ifndef FONT_DIR
#error "FONT_DIR: the folder with main/fonts/term*.bin (test/fuzz.sh sets it)"
#endif

// The three fonts and the terminal size each gives (screen.c: 720 / h - 1 rows, 1280 / w columns)
static const char *const FONT_FILES[] = {"term10x20.bin", "term12x24.bin", "term16x32.bin"};
static const int ROWS[] = {35, 29, 21}, COLS[] = {128, 106, 80};
static font_t s_fonts[3];
static uint16_t *s_fb;
static int s_size; // which of the three the terminal has now
static cell_t s_shown[TERM_MAX_ROWS * TERM_MAX_COLS]; // what is on the glass

// The rule from test/fuzz.c: the cursor the drawing task gets is on the screen.
static void look(bool flip)
{
    int rows, cols;
    term_cursor_t c;
    term_get_size(&rows, &cols);
    cell_t *cells = malloc((size_t)rows * cols * sizeof(cell_t));
    term_snapshot(cells, &c);
    if (c.row < 0 || c.col < 0 || (c.visible && (c.row >= rows || c.col >= cols))) {
        fprintf(stderr, "cursor at %d,%d of %d x %d\n", c.row, c.col, rows, cols);
        __builtin_trap();
    }
    // As screen.c draws: only the cells that changed, and the cursor's.
    // Drawing every cell each time took five sixths of the time.
    const font_t *f = &s_fonts[s_size];
    for (int i = 0; i < rows * cols; i++) {
        const int x = i % cols * f->w, y = i / cols * f->h, cursor = i == c.row * cols + c.col && c.visible ? c.shape : 0;
        const cell_t *n = &cells[i], *o = &s_shown[i];
        if (!cursor && n->cp == o->cp && n->fg == o->fg && n->bg == o->bg && n->attr == o->attr) continue;
        if (y + f->h <= SCREEN_H && x + f->w <= SCREEN_W) render_cell(s_fb, flip, f, x, y, &cells[i], cursor);
        s_shown[i] = cells[i];
    }
    free(cells);
}

static void put(const char *line, void *arg) { (void)line; (void)arg; }

// A new terminal, as at the Tab5's start: nothing of the last input is left.
static void fresh(int size)
{
    memset(s_hist, 0, sizeof(s_hist));
    s_hist_next = s_hist_count = s_offset = 0;
    s_out_len = 0;
    s_cursor = (VTermPos){0, 0};
    s_cursor_visible = true;
    s_altscreen = false;
    s_cursor_shape = 1;
    s_attn = s_attn_asked = s_attn_ever = false;
    s_attn_ms = 0;
    s_size = size;
    for (size_t i = 0; i < sizeof(s_shown) / sizeof(s_shown[0]); i++) s_shown[i] = (cell_t){.cp = ' ', .fg = rgb565(COLOR_FG), .bg = rgb565(COLOR_BG)};
    if (!term_init(ROWS[size], COLS[size])) __builtin_trap();
}

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    for (int i = 0; i < 3; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", FONT_DIR, FONT_FILES[i]);
        FILE *f = fopen(path, "rb");
        if (!f) { perror(path); exit(2); }
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        rewind(f);
        uint8_t *data = malloc(n); // kept for as long as the program runs, as on the board
        if (fread(data, 1, n, f) != (size_t)n || !font_open(&s_fonts[i], data)) { fprintf(stderr, "%s: not a font\n", path); exit(2); }
        fclose(f);
    }
    s_fb = calloc((size_t)PANEL_W * PANEL_H, sizeof(uint16_t));
    return 0;
}

// Copied into a block of its own, so that reading past its end is noticed.
static void server(const uint8_t *p, size_t n)
{
    if (!n) return;
    char *copy = malloc(n);
    memcpy(copy, p, n);
    term_write(copy, n);
    free(copy);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 1) return 0;
    fresh(data[0] % 3);
    const uint8_t *p = data + 1, *end = data + size, *from = p;
    while (p < end) {
        if (!(end - p >= 3 && p[0] == 0xff && p[1] == 0xfe)) { p++; continue; }
        server(from, p - from);
        const uint8_t op = p[2];
        p += 3;
        // An argument byte, 0 when the input ends.
#define ARG() (p < end ? *p++ : 0)
        switch (op & 7) {
        case 0: // a font change: screen.c gives the terminal its new size
            s_size = (op >> 3) % 3;
            term_resize(ROWS[s_size], COLS[s_size]);
            break;
        case 1: // the session ended, perhaps in the middle of something
            term_reset();
            if (term_app_mode()) __builtin_trap(); // still on the alternate screen
            break;
        case 2: // back (> 0) or forward in the history; with bit 3 at a cell, as a touch does
            if (op & 8) {
                const int8_t lines = ARG(), row = ARG();
                term_scroll_at(lines, row, (int8_t)ARG()); // < 0: at the cursor
            } else {
                term_scroll((int8_t)ARG());
            }
            break;
        case 3: {                                   // a key: how it is encoded depends on the modes the server set
            const uint8_t code = ARG(), mods = ARG();
            const key_event_t k = {.code = code % (KEY_DISCONNECT + 1), .mods = mods & 7, .cp = ARG()};
            term_key(&k);
            break;
        }
        case 4: // what the drawing task does, also upside down, and the status bar's mark
            look(op & 8);
            term_attention((uint32_t)(op >> 4) * 300);
            break;
        case 5: {                    // what is sent back to the server
            char out[300];
            while (term_read_output(out, sizeof(out)) > 0) { }
            break;
        }
        case 6: term_dump_text(put, NULL); break; // the screen as text, as the tests read it
        case 7: break; // a break between two reads from the network
        }
#undef ARG
        from = p;
    }
    server(from, end - from);
    // The cursor rule once more, from the numbers term_snapshot() would hand
    // out: a whole snapshot here took half the time of a short input.
    const int row = s_cursor.row + s_offset;
    if (row < 0 || s_cursor.col < 0 || (s_cursor_visible && row < s_rows && s_cursor.col >= s_cols)) __builtin_trap();
    // Gone again: libFuzzer looks for leaks after each input that didn't free all it took.
    vterm_free(s_vt);
    s_vt = NULL;
    return 0;
}
