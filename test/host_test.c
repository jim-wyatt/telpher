/*
 * Tests that run on the PC (test/run.sh).
 *
 *   host_test unit                     keymap and key encoding checks
 *   host_test run OUT.ppm ROWSxCOLS FONT SECONDS KEYS CMD...
 *       runs CMD in a pseudo terminal, types KEYS after a second, and saves
 *       what the Tab5's screen would show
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

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "unit")) return unit();
    if (argc < 8) return 2;
    int rows, cols;
    sscanf(argv[3], "%dx%d", &rows, &cols);
    FILE *ff = fopen(argv[4], "rb");
    static uint8_t fdata[2 << 20];
    if (!ff || !fread(fdata, 1, sizeof(fdata), ff)) return 1;
    font_t font;
    if (!font_open(&font, fdata)) return 1;
    const int seconds = atoi(argv[5]);
    const char *keys = argv[6];

    term_init(rows, cols);
    int fd;
    struct winsize ws = {.ws_row = rows, .ws_col = cols};
    pid_t pid = forkpty(&fd, NULL, NULL, &ws);
    if (pid == 0) {
        setenv("TERM", "xterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);
        execvp(argv[7], argv + 7);
        _exit(127);
    }
    const uint32_t t0 = now_ms();
    size_t in = 0, typed = 0;
    bool open = true;
    while (open && now_ms() - t0 < (uint32_t)seconds * 1000) {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        if (poll(&p, 1, 20) > 0) {
            char buf[4096];
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n <= 0) { open = false; break; }
            in += n;
            term_write(buf, n);
        }
        if (now_ms() - t0 > 1000 + typed * 60 && keys[typed]) { if (write(fd, keys + typed, 1) != 1) break; typed++; }
        char out[512];
        size_t n = term_read_output(out, sizeof(out));
        if (n && write(fd, out, n) < 0) break;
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
