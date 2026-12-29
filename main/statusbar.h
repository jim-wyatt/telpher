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
// Two have a background of their own: SC_CALL, the "needs you" mark, and
// SC_ALARM, the low-battery notice.
typedef enum {
    SC_LABEL,
    SC_MODS,
    SC_CLOCK,
    SC_TEXT,
    SC_DIM,
    SC_WIFI,
    SC_OK,
    SC_WARN,
    SC_BAD,
    SC_CALL,
    SC_ALARM
} status_color_t;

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
    bool battery_low;       // the low-battery notice is up (status_battery_warn())
    int vpn;                // 0 none, 1 down, 2 up, 3 failed
    bool locked, trial;     // keys wait for the passphrase; a new version is on trial
    bool wanted;            // a program on the server asked for you (term_attention() in term.h)
    int mic; // 0 off, 1 the microphone is open, 2 the hub refused it, 3 it failed (voice_mark_t)
} status_in_t;

// One piece of text to draw at a column of the bottom row.
typedef struct {
    int col;
    status_color_t color;
    char text[112];         // UTF-8, from outside: draw it with a decoder that copes
} status_piece_t;

// The low-battery notice, as status_layout() gives it (SC_ALARM).
#define STATUS_BATTERY_LOW_TEXT "battery low"
// At this many percent or fewer, without a charger, the notice comes.
#define STATUS_BATTERY_LOW 10
// Whether the low-battery notice is due now, for each battery reading. It
// comes once as the battery reaches STATUS_BATTERY_LOW % without a charger,
// and again only after the battery was charged above that. *warned keeps
// what was already said: false at the start.
bool status_battery_warn(bool *warned, int percent, bool charging);

// The "needs you" mark, as status_layout() gives it (SC_CALL). Also on the lock screen.
#define STATUS_WANTED " ✻ "
// The microphone's marks (SC_ALARM while it is open: never dropped).
#define STATUS_MIC_TEXT    "MIC"
#define STATUS_MIC_REFUSED "MIC refused"
#define STATUS_MIC_FAILED  "MIC failed"
#define STATUS_MAX_PIECES 14
// Lay out the bottom row for a screen cols characters wide: fills out[] (room
// for STATUS_MAX_PIECES) and returns the number of pieces. Pieces never overlap
// and stay inside cols, for 30 columns or more (the Tab5 has 80 or more; the
// clock, battery, signal, VPN and "needs you" are never dropped and need about 27,
// and MIC never either: with it, below about 34 columns, the signal and VPN go).
// When the row is too full, less useful items are shortened or dropped first
// (see the steps in statusbar.c).
int status_layout(const status_in_t *in, int cols, status_piece_t *out);
// The signal bar for an RSSI in dBm: 1..4. RSSI is the Wi-Fi signal strength
// the radio reports: about -50 is strong, -80 weak.
int status_bars(int rssi);
// The same as four columns of rising bars, "▂▄  " for 2: the Wi-Fi screen
// (wifi_ui.c) shows it for every network, matching the bottom row.
const char *status_bars_text(int rssi);
