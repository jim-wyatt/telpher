/*
 * The layout of the bottom row (see statusbar.h): label on the left, keyboard
 * state in the middle, and on the right, from the edge inwards: time zone,
 * clock, battery, the low-battery notice, Wi-Fi, signal, VPN, "trial",
 * "locked" and the "needs you" mark. The mark is never dropped: it is why you
 * look.
 */
#include "statusbar.h"

#include <stdio.h>
#include <string.h>

#include "render.h"

// The right side, from the edge inwards
enum { ZONE, CLOCK, BATTERY, LOW, WIFI, BAR, VPN, TRIAL, LOCKED, WANTED, MIC, N };

typedef struct {
    status_color_t color;
    char text[112];
} item_t;

// How many columns a UTF-8 string takes: one per character, as put_text() in
// screen.c gives every character one cell (also a wide one, or a broken byte).
static int width(const char *s)
{
    int n = 0;
    while (*s) { render_utf8(&s); n++; }
    return n;
}

// Cut to at most n columns, the last one an ellipsis, at a character boundary.
static void shorten(char *s, int n)
{
    if (width(s) <= n) return;
    const char *p = s;
    for (int i = 0; i < n - 1; i++) render_utf8(&p);
    strcpy(s + (p - s), "…");
}

// Blanks between two shown neighbours: the zone hugs the time, the bar the
// name, and "battery low" the percent.
static int gap(int outer, int inner)
{
    if (outer == ZONE && inner == CLOCK) return 1;
    if (outer == WIFI && inner == BAR) return 1;
    if (outer == BATTERY && inner == LOW) return 1;
    return 2;
}

// The percent is a guess from the voltage, which sags and recovers with the
// load: a reading that wanders between 10 and 11 % is no charge. Only a
// reading above the level while charging arms the notice again.
bool status_battery_warn(bool *warned, int percent, bool charging)
{
    if (percent > STATUS_BATTERY_LOW) {
        if (charging) *warned = false;
        return false;
    }
    if (charging || *warned) return false;
    *warned = true;
    return true;
}

int status_bars(int rssi) { return rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : 1; }

const char *status_bars_text(int rssi)
{
    static const char *const T[] = {"▂   ", "▂▄  ", "▂▄▆ ", "▂▄▆█"};
    return T[status_bars(rssi) - 1]; // the same thresholds as the bottom row
}

int status_layout(const status_in_t *in, int cols, status_piece_t *out)
{
    // Right side, from the edge inwards. Each item may be dropped (shown = false)
    // or shortened when the row is too full.
    item_t it[N] = {{0}};
    bool shown[N] = {false};
    snprintf(it[CLOCK].text, sizeof(it[CLOCK].text), "%s", in->clock);
    it[CLOCK].color = in->zone[0] ? SC_CLOCK : SC_DIM;
    shown[CLOCK] = true;
    if (in->zone[0]) { snprintf(it[ZONE].text, sizeof(it[ZONE].text), "%s", in->zone); it[ZONE].color = SC_DIM; shown[ZONE] = true; }
    if (in->battery >= 0) {
        snprintf(it[BATTERY].text, sizeof(it[BATTERY].text), "%s%d%%", in->charging ? "+" : "", in->battery);
        it[BATTERY].color = in->charging ? SC_OK : in->battery < 15 ? SC_BAD : SC_TEXT;
        shown[BATTERY] = true;
    }
    if (in->battery_low) {
        snprintf(it[LOW].text, sizeof(it[LOW].text), STATUS_BATTERY_LOW_TEXT);
        it[LOW].color = SC_ALARM;
        shown[LOW] = true;
    }
    if (in->bars > 0) {
        static const char *const B[] = {"", "▂", "▄", "▆", "█"};
        snprintf(it[BAR].text, sizeof(it[BAR].text), "%s", B[in->bars > 4 ? 4 : in->bars]);
        it[BAR].color = in->bars == 1 ? SC_WARN : SC_WIFI;
        shown[BAR] = true;
    }
    snprintf(it[WIFI].text, sizeof(it[WIFI].text), "%s", in->wifi);
    it[WIFI].color = in->wifi_up ? SC_WIFI : SC_DIM;
    shown[WIFI] = in->wifi[0];
    if (in->vpn) {
        snprintf(it[VPN].text, sizeof(it[VPN].text), "VPN");
        it[VPN].color = in->vpn == 2 ? SC_OK : in->vpn == 3 ? SC_BAD : SC_DIM;
        shown[VPN] = true;
    }
    if (in->locked) { snprintf(it[LOCKED].text, sizeof(it[LOCKED].text), "locked"); it[LOCKED].color = SC_WARN; shown[LOCKED] = true; }
    if (in->trial) { snprintf(it[TRIAL].text, sizeof(it[TRIAL].text), "trial"); it[TRIAL].color = SC_WARN; shown[TRIAL] = true; }
    if (in->wanted) { snprintf(it[WANTED].text, sizeof(it[WANTED].text), STATUS_WANTED); it[WANTED].color = SC_CALL; shown[WANTED] = true; }
    // The microphone open is never dropped: what the room says goes to the hub
    if (in->mic >= 1 && in->mic <= 3) {
        snprintf(it[MIC].text, sizeof(it[MIC].text), "%s",
                 in->mic == 1   ? STATUS_MIC_TEXT
                 : in->mic == 2 ? STATUS_MIC_REFUSED
                                : STATUS_MIC_FAILED);
        it[MIC].color = in->mic == 1 ? SC_ALARM : SC_BAD;
        shown[MIC] = true;
    }

    char left[112], mods[48];
    snprintf(left, sizeof(left), "%s", in->left);
    snprintf(mods, sizeof(mods), "%s", in->mods);

    // Measure, and while it doesn't fit, give way one step at a time (below).
    for (int step = 0;; step++) {
        int right = 0, prev = -1;
        for (int i = 0; i < N; i++) {
            if (!shown[i]) continue;
            right += width(it[i].text) + (prev >= 0 ? gap(prev, i) : 0);
            prev = i;
        }
        const int mid = mods[0] ? width(mods) + 3 : 0; // two blanks each side (one is in the text)
        const int need = 1 + width(left) + 2 + mid + right + 1;
        if (need <= cols || step > 11) {
            if (need > cols) { // last resort: only the label gives way
                const int room = cols - (need - width(left));
                shorten(left, room > 1 ? room : 1);
            }
            break;
        }
        // What goes first: the least useful, then names, then marks that have a short form
        switch (step) {
        case 0: shorten(it[WIFI].text, 12); break;
        case 1: shorten(left, 24); break;
        case 2: if (in->mods_short[0]) snprintf(mods, sizeof(mods), "%s", in->mods_short); break;
        case 3: shorten(it[WIFI].text, 6); shorten(left, 16); break;
        case 4: shown[WIFI] = false; break;      // the bars stay
        case 5: shorten(left, 10); break;
        case 6:
            shown[ZONE] = false;
            if (in->mic >= 2) snprintf(it[MIC].text, sizeof(it[MIC].text), "MIC!");
            break;
        case 7: shown[LOCKED] = shown[TRIAL] = false; break;
        case 8: mods[0] = 0; break;
        case 9: shown[LOW] = false; break; // the red percent stays
        // MIC is never dropped ("refused" and "failed" became "MIC!" in step 6).
        // Only with it, below about 34 columns (never on the Tab5), the signal and the VPN give way.
        case 10: shown[BAR] = false; break;
        case 11: shown[VPN] = false; break;
        }
    }

    int n = 0, col = cols - 1;
    for (int i = 0; i < N; i++) { // place from the edge
        if (!shown[i]) continue;
        col -= width(it[i].text);
        out[n].col = col;
        out[n].color = it[i].color;
        snprintf(out[n].text, sizeof(out[n].text), "%s", it[i].text);
        n++;
        // the gap to the next item inwards
        int next = i + 1;
        while (next < N && !shown[next]) next++;
        if (next < N) col -= gap(i, next);
    }
    const int right_start = col;

    out[n].col = 1;
    out[n].color = SC_LABEL;
    snprintf(out[n].text, sizeof(out[n].text), "%s", left);
    const int left_end = 1 + width(left);
    n++;
    if (mods[0]) {
        const int w = width(mods);
        int c = cols / 2 - w / 2;
        if (c < left_end + 1) c = left_end + 1;
        if (c + w > right_start - 2) c = right_start - 2 - w; // apart from the yellow marks on the right
        out[n].col = c;
        out[n].color = SC_MODS;
        snprintf(out[n].text, sizeof(out[n].text), "%s", mods);
        n++;
    }
    return n;
}
