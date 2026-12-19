/*
 * Can output from a hostile server harm the terminal?
 * Built by test/run.sh with memory checks on (AddressSanitizer, UBSan).
 *   fuzz SEED SECONDS FONT     first the sequences that once did, then random ones
 *
 * Fuzzing means feeding a program a flood of random and half-broken input and
 * watching whether it crashes, hangs or touches memory it shouldn't. Everything
 * an SSH server prints goes into main/term.c and libvterm, so a server we don't
 * trust could try exactly that. This is a small fuzzer of its own: it builds
 * plausible escape sequences rather than pure noise, which reaches the deep
 * corners of the parser much sooner.
 *
 * The compiler options in test/run.sh do the watching. AddressSanitizer stops
 * the program at the first read or write outside a block of memory, which on
 * the board would go unnoticed or crash much later. UBSan does the same for
 * undefined behaviour such as overflowing an int. A hang is caught by alarm().
 *
 * It uses the real main/term.c and main/render.c, the same files the app is
 * built from; only the screen is a block of memory instead of the panel. A
 * failure prints its seed: running again with that seed repeats it exactly.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "keymap.h"
#include "render.h"
#include "term.h"

// A tiny random number generator (xorshift) instead of rand(): the same seed
// gives the same run on every PC, so a failure can be repeated. 0..n-1.
static unsigned long long s_x;
static unsigned rnd(unsigned n)
{
    s_x ^= s_x << 13; s_x ^= s_x >> 7; s_x ^= s_x << 17;
    return (s_x >> 11) % n;
}

// What is being tried now, for the failure message. alarm(5) before each step
// sends SIGALRM if the step is still running five seconds later: a hang.
static const char *s_now = "";
static void on_alarm(int sig) { fprintf(stderr, "FAIL hangs: %s\n", s_now); _exit(1); }

static void feed(const char *p, size_t n) // from a block of its own, so that reading past it is noticed
{
    char *copy = malloc(n ? n : 1);
    memcpy(copy, p, n);
    term_write(copy, n);
    free(copy);
}
#define W(s) feed(s, sizeof(s) - 1)

static void look(void) // what the drawing task does
{
    int rows, cols;
    term_cursor_t c;
    term_get_size(&rows, &cols);
    cell_t *cells = malloc((size_t)rows * cols * sizeof(cell_t));
    term_snapshot(cells, &c);
    if (c.row < 0 || c.col < 0 || (c.visible && (c.row >= rows || c.col >= cols))) {
        fprintf(stderr, "FAIL cursor at %d,%d of %d x %d: %s\n", c.row, c.col, rows, cols, s_now);
        _exit(1);
    }
    free(cells);
}

static int s_found;
static void find_vim(const char *line, void *arg) { s_found |= strncmp(line, "VIM", 3) == 0; }

static void known(void) // each of these wrote out of bounds, crashed or hung once
{
    char b[1200];
    int n;
#define CASE(name) look(); term_reset(); term_resize(35, 128); W("\x1b[2J\x1b[Hhello\r\n"); alarm(5); s_now = name
    CASE("more than 16 arguments");
    n = sprintf(b, "\x1b[");
    for (int i = 0; i < 40; i++) n += sprintf(b + n, "1;");
    n += sprintf(b + n, "305419896m");
    feed(b, n);
    W("\x1b[99999999999999999999999999999C");
    CASE("C1 characters as UTF-8");
    W("\x1b[1;1H");
    for (int i = 0; i < 200; i++) W("\xc2\x85");
    look();
    W("\x1bH\x1b[K");
    term_resize(21, 80);
    CASE("restoring a cursor from a larger screen");
    W("\x1b[35;128H\x1b" "7");
    term_resize(21, 80);
    W("\x1b" "8XY\x1bH\x1b[1K");
    CASE("repeating a combining character");
    W("\r\xcc\x80\x1b[5b");
    CASE("repeating a wide character up to the edge");
    W("\x1b[1;1H\xe4\xb8\xad\x1b[1;126H\x1b[9b");
    CASE("two characters from the last byte of a block");
    W("a\xc3");
    memset(b, 'a', 1024);
    b[1022] = (char)0xc3;
    feed(b, 1024);
    CASE("endless combining characters");
    for (int i = 0; i < 1024; i += 2) memcpy(b + i, "\xcc\x80", 2);
    W("a");
    for (int i = 0; i < 2000; i++) feed(b, 1024);
    CASE("a string that breaks off after ESC and a control character");
    feed("\x1bP$q\x1b\0", 6);
    W("\x18\x1b]52;c;\x1b\n");
    W("\x18\x1b_\x1b");
    feed("\0", 1);
    W("\x18");
    CASE("an OSC number too long for an int");
    W("\x1b]99999999999999999999999999;x\x07\x1b]4294967297;y\x1b\\");
    CASE("a DECRQSS request with bytes above 127");
    W("\x1bP$q\xff\xfe\xfd\x1b\\\x1bP$q\xc3\xa9m\x1b\\");
    CASE("a session that ends inside an escape sequence");
    W("\x1b[?1049hALT\x1b]0;title");
    term_reset();
    if (term_app_mode()) { fprintf(stderr, "FAIL still on the alternate screen\n"); _exit(1); }
    CASE("font change inside a full-screen program");
    W("\x1b[?1049h");
    for (int i = 0; i < 34; i++) W("VIM\r\n");
    term_resize(21, 80);
    W("\x1b[?1049l");
    for (int i = 0; i < 4; i++) { term_scroll(14); term_dump_text(find_vim, NULL); }
    if (s_found) { fprintf(stderr, "FAIL its lines ended up in the history\n"); _exit(1); }
    term_scroll(-1000);
    CASE("");
    alarm(0);
}

static int control_string(char *b) // DCS, OSC, APC, PM and SOS: short or long, whole or cut off
{
    static const char *START[] = {"\x1bP", "\x1bP$q", "\x1bP$qm", "\x1bP$q q", "\x1bP$qr", "\x1bP+q", "\x1b]", "\x1b]0;", "\x1b]2;",
                                  "\x1b]8;;", "\x1b]8;id=1;", "\x1b]52;c;", "\x1b]52;", "\x1b]52;c;?", "\x1b]4;1;", "\x1b]10;?",
                                  "\x1b]9;", "\x1b]777;notify;", "\x1b_", "\x1b^", "\x1bX"};
    static const char *END[] = {"\x07", "\x1b\\", "\x9c", "\xc2\x9c", "\x18", "\x1a", "\x1b", ""}; // BEL, ST, C1 ST, CAN, SUB, ESC, none
    int n = sprintf(b, "%s", START[rnd(sizeof(START) / sizeof(*START))]);
    for (int k = rnd(6) ? rnd(60) : rnd(9000); k; k--) {
        const unsigned r = rnd(10);
        b[n++] = r < 5 ? 32 + rnd(95) : r < 7 ? "0123456789;:?$\"' !qrmpc"[rnd(23)] : r < 8 ? "ABCDabcd+/="[rnd(11)] : r < 9 ? rnd(256) : 27;
    }
    if (rnd(5)) n += sprintf(b + n, "%s", END[rnd(sizeof(END) / sizeof(*END) - 1)]); // otherwise cut off: what comes next ends up inside
    return n;
}

// One piece of random server output: 1 to 12 parts, each a cursor move, a
// colour, a mode switch, text, wide or combining characters, raw bytes, or a
// control string. Returns its length in bytes.
static int some_output(char *b)
{
    static const char FINAL[] = "@ABCDEFGHIJKLMPSTXZ`abcdefghjklmnpqrs";
    static const int MODES[] = {1, 5, 6, 7, 12, 25, 69, 1004, 1047, 1048, 1049, 2004};
    static const int MOUSE[] = {1000, 1002, 1003, 1006}; // mouse reports: what to send, and how
#define FINAL_CHAR FINAL[rnd(sizeof(FINAL) - 1)]
    int n = 0, k;
    for (int todo = 1 + rnd(12); todo; todo--) {
        switch (rnd(17)) {
        case 0: case 1: case 2: n += sprintf(b + n, "\x1b[%s%u;%u%c", rnd(8) ? "" : "?", rnd(140), rnd(140), FINAL_CHAR); break;
        case 3:
            n += sprintf(b + n, "\x1b[");
            for (k = rnd(22); k; k--) n += sprintf(b + n, "%u%c", rnd(256), rnd(9) ? ';' : ':');
            b[n++] = rnd(2) ? 'm' : FINAL_CHAR;
            break;
        case 4: {
            const int mode = rnd(4) ? MODES[rnd(12)] : MOUSE[rnd(4)];
            n += sprintf(b + n, "\x1b[?%d%c", mode, rnd(2) ? 'h' : 'l');
            break;
        }
        case 5: n += sprintf(b + n, "\x1b[%d%c", rnd(2) ? 4 : 20, rnd(2) ? 'h' : 'l'); break;
        case 6: b[n++] = 27; b[n++] = "78cDEHMNOn=>~}|"[rnd(15)]; break;
        case 7: n += sprintf(b + n, "\x1b#%c", "34568"[rnd(5)]); break;
        case 8: for (k = rnd(200); k; k--) b[n++] = 32 + rnd(95); break;
        case 9: for (k = rnd(40); k; k--, n += 3) memcpy(b + n, "\xe4\xb8\xad", 3); break;
        case 10: for (k = rnd(20); k; k--, n += 2) memcpy(b + n, "\xcc\x80", 2); break;
        case 11: for (k = rnd(20); k; k--) b[n++] = rnd(256); break;
        case 12: for (k = rnd(10); k; k--) b[n++] = "\r\n\b\t\x0b\x0e\x0f"[rnd(7)]; break;
        case 13: b[n++] = 0xc2; b[n++] = 0x80 + rnd(32); break;
        case 14: n += sprintf(b + n, rnd(2) ? "\x1b[%u;%ur" : "\x1b]%d;title %u\x07", rnd(40), rnd(40)); break;
        case 15: case 16: n += control_string(b + n); break;
        }
    }
    return n;
}

int main(int argc, char **argv)
{
    static const int ROWS[] = {35, 29, 21}, COLS[] = {128, 106, 80};
    static char b[1 << 17], out[300]; // 12 parts of up to 9000 bytes
    if (argc < 4) return 2;
    s_x = strtoull(argv[1], NULL, 10) * 0x9E3779B97F4A7C15ull + 1;
    FILE *f = fopen(argv[3], "rb");
    if (!f) return 2;
    static uint8_t data[1 << 20];
    const size_t size = fread(data, 1, sizeof(data), f);
    uint8_t *exact = malloc(size);
    memcpy(exact, data, size);
    font_t font;
    font_open(&font, exact);
    uint16_t *fb = malloc(720 * 1280 * 2);
    signal(SIGALRM, on_alarm);
    term_init(35, 128);
    // The cases that once went wrong first, then random output until the time
    // is up. Now and then the size, the scrolling, a reset or a key come in
    // between, as they would on the Tab5, and the cells are drawn.
    known();
    s_now = "random output";
    long rounds = 0;
    for (const time_t end = time(NULL) + atoi(argv[2]); time(NULL) < end; rounds++) {
        alarm(5);
        feed(b, some_output(b));
        if (!rnd(12)) { const int k = rnd(3); term_resize(ROWS[k], COLS[k]); }
        if (!rnd(20)) term_scroll((int)rnd(60) - 25);
        if (!rnd(20)) { // a touch: at a cell, which may be off the screen
            const int row = (int)rnd(80) - 10, col = (int)rnd(160) - 10;
            term_scroll_at((int)rnd(60) - 25, row, col);
        }
        if (!rnd(200)) term_reset();
        if (!rnd(9)) {
            const key_event_t k = {.code = 1 + rnd(KEY_F12), .mods = rnd(8), .cp = rnd(128)};
            term_key(&k);
        }
        while (term_read_output(out, sizeof(out)) > 0) { }
        if (!rnd(6)) look();
        if (!rnd(60)) {
            int rows, cols;
            term_cursor_t c;
            term_get_size(&rows, &cols);
            cell_t *cells = malloc((size_t)rows * cols * sizeof(cell_t));
            term_snapshot(cells, &c);
            const int rows_fit = 720 / font.h;
            for (int i = 0; i < rows * cols; i++) {
                if (i / cols < rows_fit && (i % cols + 1) * font.w <= 1280) render_cell(fb, rnd(2), &font, i % cols * font.w, i / cols * font.h, &cells[i], i % 4);
            }
            free(cells);
        }
    }
    free(fb);
    free(exact);
    printf("ok   known attacks, and %ld rounds of random output (seed %s)\n", rounds, argv[1]);
    return 0;
}
