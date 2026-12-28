/*
 * libFuzzer target: the status bar (main/statusbar.c) and the UTF-8 decoder
 * it draws with (render_utf8() in main/render.c). Built and run by test/fuzz.sh.
 *
 * The Wi-Fi name comes from the network: any access point can call itself
 * anything, in up to 32 bytes that need not be UTF-8. The label on the left
 * is the SSH session's "user@host". The rest is the board's own state.
 *
 * Input: 3 bytes of state (text size, signal, battery, VPN and other marks,
 * among them the "needs you" mark),
 * then the Wi-Fi name and the label, separated by a 0 byte.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render.h"
#include "statusbar.h"

static const int COLS[] = {128, 106, 80}; // the three fonts (screen.c)

// The rules of render_utf8() (render.h), and the number of columns s takes.
static int columns(const char *s)
{
    int n = 0;
    while (*s) {
        const char *was = s;
        const uint32_t cp = render_utf8(&s);
        if (s <= was || memchr(was, '\0', s - was)) __builtin_trap(); // on by at least a byte, never past the end
        if (cp > 0x10ffff || (cp >= 0xd800 && cp < 0xe000)) __builtin_trap();
        if (cp < 0x20 || (cp >= 0x7f && cp < 0xa0)) __builtin_trap(); // never a control character
        n++;
    }
    return n;
}

// A copy in a block of its own, so that reading past its end is noticed.
static char *text(const uint8_t *p, size_t n, size_t max)
{
    if (n > max) n = max;
    char *s = malloc(n + 1);
    memcpy(s, p, n);
    s[n] = '\0';
    return s;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 3) return 0;
    const uint8_t a = data[0], b = data[1], c = data[2];
    const uint8_t *rest = data + 3, *end = data + size, *sep = memchr(rest, 0, end - rest);
    // An SSID has at most 32 bytes (net.c keeps 33 with the NUL); a label fits screen.c's s_left[112].
    char *wifi = text(rest, (sep ? sep : end) - rest, 32);
    char *left = sep ? text(sep + 1, end - sep - 1, 111) : text(rest, 0, 0);
    static const char *const MODS[][2] = {
        {"", ""}, {" Shift", " ⇧"}, {" CAPS Ctrl Alt Sym", " ⇪ ⌃ ⌥ Sym"}, {" ↑ 1000 lines back", " ↑1000"},
    };
    static const char *const ZONES[] = {"", "UTC", "CEST", "+0530"};
    const int cols = COLS[(a & 3) % 3];
    const status_in_t in = {
        .left = left[0] ? left : "tab5",
        .mods = MODS[a >> 2 & 3][0],
        .mods_short = MODS[a >> 2 & 3][1],
        .clock = a & 16 ? "14:05" : "--:--",
        .zone = ZONES[a >> 5 & 3],
        .wifi = wifi,
        .wifi_up = a & 128,
        .bars = b % 5,
        .battery = (int)(c % 102) - 1, // -1: unknown
        .charging = b & 8,
        .vpn = b >> 4 & 3,
        .locked = b & 64,
        .trial = b & 128,
        .wanted = c & 128,
        .mic = c >> 5 & 3, // off, open, refused, failed
    };
    columns(wifi);
    columns(left);
    status_piece_t out[STATUS_MAX_PIECES]; // as many as screen.c has
    memset(out, 0, sizeof(out));
    const int n = status_layout(&in, cols, out);
    if (n < 1 || n > STATUS_MAX_PIECES) __builtin_trap();
    // "Pieces never overlap and stay inside cols."
    int from[STATUS_MAX_PIECES], to[STATUS_MAX_PIECES];
    for (int i = 0; i < n; i++) {
        if (!memchr(out[i].text, '\0', sizeof(out[i].text))) __builtin_trap();
        from[i] = out[i].col;
        to[i] = out[i].col + columns(out[i].text);
        if (from[i] < 0 || to[i] > cols) {
            fprintf(stderr, "piece %d \"%s\" at columns %d to %d of %d\n", i, out[i].text, from[i], to[i], cols);
            __builtin_trap();
        }
        for (int j = 0; j < i; j++) {
            if (from[i] < to[j] && from[j] < to[i]) {
                fprintf(stderr, "\"%s\" (%d-%d) on \"%s\" (%d-%d), %d columns\n", out[i].text, from[i], to[i], out[j].text, from[j], to[j], cols);
                __builtin_trap();
            }
        }
    }
    free(wifi);
    free(left);
    return 0;
}
