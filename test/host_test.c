/*
 * Tests that run on the PC (test/run.sh).
 *
 *   host_test unit                     keymap and key encoding checks
 *   host_test run OUT.ppm ROWSxCOLS FONT SECONDS KEYS CMD...
 *       runs CMD in a pseudo terminal, types KEYS after a second, and saves
 *       what the Tab5's screen would show
 *   host_test cast OUT.json ROWSxCOLS FONT SECONDS KEYS FPS CMD...
 *       the same, but saves every change of the screen (see "Recording" below);
 *       {500} in KEYS waits 500 ms
 */
#define _GNU_SOURCE
#include <assert.h>
#include <poll.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "keymap.h"
#include "render.h"

static uint32_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void expect(const char *what, const char *want, size_t n)
{
    char got[64];
    size_t len = term_read_output(got, sizeof(got));
    if (len != n || memcmp(got, want, n)) {
        printf("FAIL %s: got", what);
        for (size_t i = 0; i < len; i++) printf(" %02x", (unsigned char)got[i]);
        printf("\n");
        exit(1);
    }
    printf("ok   %s\n", what);
}
#define EXPECT(what, s) expect(what, s, sizeof(s) - 1)

static void press(int r, int c, uint32_t t)
{
    key_event_t e;
    if (keymap_event(r, c, true, t, &e)) term_key(&e);
}
static void rel(int r, int c, uint32_t t) { key_event_t e; keymap_event(r, c, false, t, &e); }
static void tap(int r, int c, uint32_t t) { press(r, c, t); rel(r, c, t + 50); }

// Decode a string whose NUL is the last byte of a malloc'ed block, so that
// a sanitizer build notices any read beyond it. Returns the code points as
// "U+XXXX " text.
static const char *utf8_of(const char *bytes, size_t n)
{
    static char out[256];
    char *buf = malloc(n + 1);
    memcpy(buf, bytes, n);
    buf[n] = 0;
    const char *p = buf;
    out[0] = 0;
    while (*p) {
        const uint32_t cp = render_utf8(&p);
        assert(p <= buf + n);
        sprintf(out + strlen(out), "%X ", cp);
    }
    free(buf);
    return out;
}
#define UTF8(what, s, want) do { \
        if (strcmp(utf8_of(s, sizeof(s) - 1), want)) { printf("FAIL utf8 %s: got %s\n", what, utf8_of(s, sizeof(s) - 1)); exit(1); } \
        printf("ok   utf8 %s\n", what); } while (0)

static void utf8_unit(void)
{
    UTF8("ASCII", "Hi!", "48 69 21 ");
    UTF8("2 bytes", "\xc3\xa9", "E9 ");
    UTF8("3 bytes", "\xe2\x82\xac", "20AC ");
    UTF8("4 bytes", "\xf0\x9f\x98\x80", "1F600 ");
    UTF8("cut after 1st of 2", "a\xc3", "61 FFFD ");
    UTF8("cut after 1st of 3", "a\xe0", "61 FFFD ");
    UTF8("cut after 2nd of 3", "a\xe2\x82", "61 FFFD ");
    UTF8("cut after 1st of 4", "a\xf0", "61 FFFD ");
    UTF8("cut after 2nd of 4", "a\xf0\x9f", "61 FFFD ");
    UTF8("cut after 3rd of 4", "a\xf0\x9f\x98", "61 FFFD ");
    UTF8("broken, then ASCII", "\xe2\x82z", "FFFD 7A ");
    UTF8("broken, then a new character", "\xe2\xc3\xa9", "FFFD E9 ");
    UTF8("lone continuation bytes", "\x80\xbf", "FFFD FFFD ");
    UTF8("C0 and C1 (overlong)", "\xc0\xaf\xc1\xbf", "FFFD FFFD FFFD FFFD ");
    UTF8("overlong 3 bytes", "\xe0\x80\xaf", "FFFD ");
    UTF8("overlong 4 bytes", "\xf0\x80\x80\xaf", "FFFD ");
    UTF8("surrogate", "\xed\xa0\x80", "FFFD ");
    UTF8("above U+10FFFF", "\xf4\x90\x80\x80", "FFFD ");
    UTF8("F5 and FF", "\xf5\xff", "FFFD FFFD ");
    UTF8("control characters", "a\n\x1b\x7f\xc2\x85", "61 FFFD FFFD FFFD FFFD ");
}

static int unit(void)
{
    utf8_unit();
    key_event_t e;
    term_init(24, 80);
    tap(2, 1, 0); EXPECT("q", "q");
    tap(3, 1, 1000); tap(2, 1, 1100); tap(2, 1, 1200); EXPECT("Aa tap: one capital", "Qq");
    tap(3, 1, 2000); tap(3, 1, 2200); tap(2, 1, 2400); tap(2, 2, 2500); EXPECT("Aa double tap: caps lock", "QW");
    tap(3, 1, 4000); tap(2, 1, 4100); EXPECT("Aa tap ends caps lock", "q");
    press(3, 1, 5000); tap(2, 1, 5100); tap(2, 2, 5200); rel(3, 1, 5300); tap(2, 1, 5400); EXPECT("Aa held", "QWq");
    press(4, 0, 6000); tap(4, 4, 6100); tap(1, 11, 6150); tap(1, 13, 6200); rel(4, 0, 6300); EXPECT("Ctrl+C Ctrl+[ Ctrl+\\", "\x03\x1b\x1c");
    press(4, 1, 7000); tap(4, 6, 7100); tap(3, 13, 7200); rel(4, 1, 7300); EXPECT("Alt+B Alt+Enter", "\x1b" "b\x1b\r");
    press(3, 0, 8000); tap(1, 8, 8100); tap(1, 13, 8150); tap(0, 1, 8200); tap(3, 11, 8300); tap(4, 9, 8400); rel(3, 0, 8500);
    EXPECT("Sym: / | F1 PgUp ,", "/|\x1bOP\x1b[5~,");
    tap(3, 11, 9000); EXPECT("Up", "\x1b[A");
    term_write("\x1b[?1h", 5); tap(3, 11, 9100); EXPECT("Up in application mode", "\x1bOA");
    press(3, 1, 9500); tap(2, 0, 9600); rel(3, 1, 9700); EXPECT("Shift+Tab", "\x1b[Z");
    term_write("\x1b[c", 3); char b[64]; assert(term_read_output(b, 64) > 3); printf("ok   answers a terminal query\n");
    press(2, 1, 10000); term_discard_output();
    assert(!keymap_repeat(10300, &e) && keymap_repeat(10401, &e) && e.cp == 'q' && !keymap_repeat(10410, &e) && keymap_repeat(10440, &e));
    rel(2, 1, 10500); assert(!keymap_repeat(11000, &e)); printf("ok   key repeat\n");
    press(4, 0, 12000); press(4, 1, 12010); assert(keymap_event(0, 12, true, 12020, &e) && e.code == KEY_FONT_BIGGER);
    printf("ok   Ctrl+Alt+plus: font\n");
    return 0;
}

/* ---- Recording ------------------------------------------------------------
 * The screen over time as JSON, for a player that knows nothing of terminals:
 *
 *   {"v":1, "cols":106, "rows":29, "font":"12x24",
 *    "frames":[[ms, cursor, [[row, col, "text", fg, bg, attrs], ...]], ...],
 *    "colors":["#d6dde6", ...], "ms":10000}
 *
 * frames  Only what changed since the frame before. The first one has every
 *         cell, so a player can start, or start again, with any old picture.
 * ms      Since the start; the last "ms" is the length of the recording.
 * cursor  0 if hidden, else [row, col, shape]: 1 block (swap fg and bg of the
 *         cell), 2 underline, 3 bar at the left edge (both in the cell's fg).
 * text    One code point (not UTF-16 unit) per cell, from col to the right.
 *         Draw each one clipped to its own cell, as the Tab5 does.
 * fg, bg  Indexes into colors. Reverse, dim and hidden text are already
 *         applied, and the colours are the panel's (RGB565).
 * attrs   Sum of 1 bold, 2 underlined, 4 struck through, 8 double width: the
 *         right half follows as a space. The Tab5's font has no such
 *         characters and shows U+FFFD, as for all it lacks.
 */
static uint16_t s_colors[1 << 16];
static int s_ncolors;

static int color_index(uint16_t c)
{
    static int known[1 << 16]; // index + 1
    if (!known[c]) {
        s_colors[s_ncolors] = c;
        known[c] = ++s_ncolors;
    }
    return known[c] - 1;
}

// The text comes from the recorded program: whatever it is, the JSON stays
// valid, and harmless inside a <script> element too ('<').
static void put_json_char(FILE *o, uint32_t cp)
{
    if (cp > 0x10ffff || (cp >= 0xd800 && cp < 0xe000)) cp = 0xfffd;
    if (cp == '"' || cp == '\\') fprintf(o, "\\%c", cp);
    else if (cp < 0x20 || (cp >= 0x7f && cp < 0xa0) || cp == '<') fprintf(o, "\\u%04x", cp);
    else if (cp < 0x80) fputc(cp, o);
    else if (cp < 0x800) fprintf(o, "%c%c", 0xc0 | cp >> 6, 0x80 | (cp & 0x3f));
    else if (cp < 0x10000) fprintf(o, "%c%c%c", 0xe0 | cp >> 12, 0x80 | (cp >> 6 & 0x3f), 0x80 | (cp & 0x3f));
    else fprintf(o, "%c%c%c%c", 0xf0 | cp >> 18, 0x80 | (cp >> 12 & 0x3f), 0x80 | (cp >> 6 & 0x3f), 0x80 | (cp & 0x3f));
}

static bool same_look(const cell_t *a, const cell_t *b) { return a->fg == b->fg && a->bg == b->bg && a->attr == b->attr; }

static void cast_frame(FILE *o, uint32_t ms, int rows, int cols)
{
    static cell_t now[TERM_MAX_ROWS * TERM_MAX_COLS], old[TERM_MAX_ROWS * TERM_MAX_COLS];
    static bool changed[TERM_MAX_ROWS * TERM_MAX_COLS];
    static term_cursor_t old_cur;
    static bool started;
    term_cursor_t cur;
    term_snapshot(now, &cur);
    if (!cur.visible || cur.col >= cols) cur = (term_cursor_t){0};
    bool any = !started || cur.row != old_cur.row || cur.col != old_cur.col || cur.shape != old_cur.shape;
    for (int i = 0; i < rows * cols; i++) {
        changed[i] = !started || now[i].cp != old[i].cp || !same_look(&now[i], &old[i]);
        any |= changed[i];
    }
    if (!any) return;
    fprintf(o, "%s[%u,", started ? ",\n" : "", ms);
    if (cur.visible) fprintf(o, "[%d,%d,%d],[", cur.row, cur.col, cur.shape);
    else fprintf(o, "0,[");
    const char *comma = "";
    for (int r = 0; r < rows; r++) {
        const cell_t *line = now + r * cols;
        for (int c = 0; c < cols;) {
            if (!changed[r * cols + c]) { c++; continue; }
            const cell_t *first = line + c;
            fprintf(o, "%s[%d,%d,\"", comma, r, c);
            for (; c < cols && changed[r * cols + c] && same_look(&line[c], first); c++) put_json_char(o, line[c].cp);
            fprintf(o, "\",%d,%d,%d]", color_index(first->fg), color_index(first->bg), first->attr);
            comma = ",";
        }
    }
    fprintf(o, "]]");
    memcpy(old, now, sizeof(old));
    old_cur = cur;
    started = true;
}

static bool cast_end(FILE *o, uint32_t ms)
{
    fprintf(o, "\n],\"colors\":[");
    for (int i = 0; i < s_ncolors; i++) {
        const uint16_t v = s_colors[i]; // to 8 bits in the same way as the picture below
        fprintf(o, "%s\"#%02x%02x%02x\"", i ? "," : "", (v >> 11) * 255 / 31, (v >> 5 & 63) * 255 / 63, (v & 31) * 255 / 31);
    }
    fprintf(o, "],\"ms\":%u}\n", ms);
    const bool ok = !ferror(o);
    return fclose(o) == 0 && ok;
}

// Length of a pause like "{500}" at the start of keys, 0 if there is none.
static size_t pause_length(const char *keys)
{
    const size_t digits = keys[0] == '{' ? strspn(keys + 1, "0123456789") : 0;
    return digits > 0 && digits < 7 && keys[1 + digits] == '}' ? digits + 2 : 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "unit")) return unit();
    const bool cast = argc > 1 && !strcmp(argv[1], "cast");
    if (argc < (cast ? 9 : 8)) return 2;
    char **cmd = argv + (cast ? 8 : 7);
    int rows, cols;
    sscanf(argv[3], "%dx%d", &rows, &cols);
    FILE *ff = fopen(argv[4], "rb");
    static uint8_t fdata[2 << 20];
    if (!ff || !fread(fdata, 1, sizeof(fdata), ff)) return 1;
    font_t font;
    if (!font_open(&font, fdata)) return 1;
    const int seconds = atoi(argv[5]);
    const char *keys = argv[6];
    const uint32_t fps = cast ? atoi(argv[7]) : 0;
    FILE *rec = NULL;
    if (cast) {
        if (rows < 1 || rows > TERM_MAX_ROWS || cols < 1 || cols > TERM_MAX_COLS || fps < 1 || fps > 60) {
            fprintf(stderr, "cast: FPS must be 1 to 60\n");
            return 2;
        }
        rec = fopen(argv[2], "we"); // e: the recorded program doesn't inherit it
        if (!rec) { perror(argv[2]); return 1; }
        fprintf(rec, "{\"v\":1,\"cols\":%d,\"rows\":%d,\"font\":\"%dx%d\",\"frames\":[\n", cols, rows, font.w, font.h);
    }

    term_init(rows, cols);
    int fd;
    struct winsize ws = {.ws_row = rows, .ws_col = cols};
    pid_t pid = forkpty(&fd, NULL, NULL, &ws);
    if (pid == 0) {
        setenv("TERM", "xterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);
        execvp(cmd[0], cmd);
        _exit(127);
    }
    const uint32_t t0 = now_ms();
    size_t in = 0;
    uint32_t next_key = 1000, next_step = 0;
    bool open = true;
    while (open && now_ms() - t0 < (uint32_t)seconds * 1000) {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        if (poll(&p, 1, cast ? 5 : 20) > 0) {
            char buf[4096];
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n <= 0) { open = false; break; }
            in += n;
            term_write(buf, n);
        }
        if (now_ms() - t0 > next_key && *keys) {
            const size_t pause = cast ? pause_length(keys) : 0;
            if (!pause && write(fd, keys, 1) != 1) break;
            next_key += pause ? atoi(keys + 1) : 60;
            keys += pause ? pause : 1;
        }
        char out[512];
        size_t n = term_read_output(out, sizeof(out));
        if (n && write(fd, out, n) < 0) break;
        const uint32_t ms = now_ms() - t0;
        if (cast && ms * fps / 1000 >= next_step) {
            cast_frame(rec, ms, rows, cols);
            next_step = ms * fps / 1000 + 1;
        }
    }
    if (cast) {
        const uint32_t ms = now_ms() - t0;
        cast_frame(rec, ms, rows, cols); // what came after the last step
        kill(pid, 9);
        if (cast_end(rec, ms)) return 0;
        perror(argv[2]);
        return 1;
    }
    static cell_t cells[TERM_MAX_ROWS * TERM_MAX_COLS];
    term_cursor_t cur;
    term_snapshot(cells, &cur);
    static uint16_t fb[PANEL_W * PANEL_H];
    uint32_t r0 = now_ms();
    for (int k = 0; k < 20; k++)
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < cols; c++)
                render_cell(fb, false, &font, c * font.w, r * font.h, &cells[r * cols + c],
                            cur.visible && cur.row == r && cur.col == c ? cur.shape : 0);
    printf("%zu bytes in, full redraw %.1f ms on the PC\n", in, (now_ms() - r0) / 20.0);
    FILE *o = fopen(argv[2], "wb");
    fprintf(o, "P6 %d %d 255\n", SCREEN_W, SCREEN_H);
    for (int y = 0; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++) {
            uint16_t v = fb[(PANEL_H - 1 - x) * PANEL_W + y];
            fputc((v >> 11) * 255 / 31, o); fputc((v >> 5 & 63) * 255 / 63, o); fputc((v & 31) * 255 / 31, o);
        }
    fclose(o);
    kill(pid, 9);
    return 0;
}
