/*
 * What goes where in the bottom row. Plain C, no ESP-IDF calls (test/ checks
 * it at all three font sizes): screen.c fills in what the board knows and
 * draws the pieces that come out.
 *
 * Kept apart from screen.c so that the hard part, deciding what fits, can be
 * tested without a Tab5. In docs/how-it-works.md this is `main/statusbar.c`.
 */
#pragma once
#include <stdbool.h>

// Roles, not colours: screen.c picks the actual colour for each.
// SC_CALL is the one with a background of its own: the "needs you" mark.
typedef enum { SC_LABEL, SC_MODS, SC_CLOCK, SC_TEXT, SC_DIM, SC_WIFI, SC_OK, SC_WARN, SC_BAD, SC_CALL } status_color_t;

// Everything the bottom row may show. screen.c fills it in about 60 times a second.
typedef struct {
    const char *left;       // session label or "tab5"
    const char *mods;       // "" or the keyboard state / lines scrolled back, with a leading space
    const char *mods_short; // the same in fewer columns, or ""
    const char *clock;      // "14:05", or "--:--" while the time is unknown
    const char *zone;       // "UTC", "EST", ... or "" while the time is unknown
    const char *wifi;       // network name, or what the Wi-Fi is doing
    bool wifi_up;
    int bars;               // signal 1..4, 0: don't show
    int battery;            // percent, -1: unknown
    bool charging;
    int vpn;                // 0 none, 1 down, 2 up, 3 failed
    bool locked, trial;     // keys wait for the passphrase; a new version is on trial
    bool wanted;            // a program on the server asked for you (term_attention() in term.h)
} status_in_t;

// One piece of text to draw at a column of the bottom row.
typedef struct {
    int col;
    status_color_t color;
    char text[112];         // UTF-8, from outside: draw it with a decoder that copes
} status_piece_t;

// The "needs you" mark, as status_layout() gives it (SC_CALL). Also on the lock screen.
#define STATUS_WANTED " ✻ "
#define STATUS_MAX_PIECES 14
// Lay out the bottom row for a screen cols characters wide: fills out[] (room
// for STATUS_MAX_PIECES) and returns the number of pieces. Pieces never overlap
// and stay inside cols, for 30 columns or more (the Tab5 has 80 or more; the
// clock, battery, signal, VPN and "needs you" are never dropped and need about 27).
// When the row is too full, less useful items are shortened or dropped first
// (see the steps in statusbar.c).
int status_layout(const status_in_t *in, int cols, status_piece_t *out);
// The signal bar for an RSSI in dBm: 1..4. RSSI is the Wi-Fi signal strength
// the radio reports: about -50 is strong, -80 weak.
int status_bars(int rssi);
// The same as four columns of rising bars, "▂▄  " for 2: the Wi-Fi screen
// (wifi_ui.c) shows it for every network, matching the bottom row.
const char *status_bars_text(int rssi);
