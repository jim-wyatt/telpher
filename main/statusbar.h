/*
 * What goes where in the bottom row. Plain C, no ESP-IDF calls (test/ checks
 * it at all three font sizes): screen.c fills in what the board knows and
 * draws the pieces that come out.
 */
#pragma once
#include <stdbool.h>

typedef enum { SC_LABEL, SC_MODS, SC_CLOCK, SC_TEXT, SC_DIM, SC_WIFI, SC_OK, SC_WARN, SC_BAD } status_color_t;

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
} status_in_t;

typedef struct {
    int col;
    status_color_t color;
    char text[112];         // UTF-8, from outside: draw it with a decoder that copes
} status_piece_t;

#define STATUS_MAX_PIECES 14
// Returns the number of pieces. Pieces never overlap and stay inside cols.
int status_layout(const status_in_t *in, int cols, status_piece_t *out);
// The signal bar for an RSSI in dBm: 1..4.
int status_bars(int rssi);
