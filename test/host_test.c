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
 *
 * Why on the PC: flashing the board takes a minute and shows little when
 * something goes wrong. The files tested here (term.c, render.c, keymap.c,
 * clock_rule.c, statusbar.c, gesture.c, usbkeys.c, target.h and the RX8130 clock
 * chip's rx8130_decode.c) are plain C with no ESP-IDF calls,
 * so the PC's gcc builds the very same code, and a test run takes a second.
 * The parts that touch hardware (screen.c, keyboard.c) are left out: this file
 * stands in for them, with a block of memory as the frame buffer and a key
 * position as the keyboard.
 *
 * "run" and "cast" start a real program (vim, tmux) in a pseudo terminal, the
 * same kind of fake terminal device that SSH gives a program on a server, and
 * show its output the way the Tab5 would: the README's picture is made this
 * way, and site/demo/record.sh makes the web page's recordings.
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

#include "clock_rule.h"
#include "gesture.h"
#include "keymap.h"
#include "render.h"
#include "rx8130_decode.h"
#include "statusbar.h"
#include "talk.h"
#include "target.h"
#include "usbkeys.h"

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

// A key at row r, column c of the Tab5 Keyboard (the layout is in keymap.c),
// pressed or let go at t milliseconds: the time matters for double taps and
// key repeat. What the key sends goes to the terminal, as it does on the Tab5.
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

/* ---- Which network time the clock takes (clock_rule.c) ---------------------- */
#define JUDGE(what, net, now, known, floor, want) MOVED_JUDGE(what, net, now, known, floor, 0, want)
#define MOVED_JUDGE(what, net, now, known, floor, moved, want) do { \
        assert(clock_judge(net, now, known, floor, moved) == want); printf("ok   rule %s\n", what); } while (0)
#define MOVED(what, moved, net, now, known, want) do { assert(clock_moved(moved, net, now, known) == (want)); \
        printf("ok   moved %s\n", what); } while (0)
#define FLOOR(what, version, date, want) do { assert(clock_floor(version, date) == (want)); \
        printf("ok   floor %s\n", what); } while (0)
#define SPAN(seconds, want) do { char t[40]; clock_span(seconds, t, sizeof(t)); \
        if (strcmp(t, want)) { printf("FAIL span %lld: \"%s\", not \"%s\"\n", (long long)(seconds), t, want); exit(1); } \
        printf("ok   span %s\n", want); } while (0)

static void clock_unit(void)
{
    const int64_t F = 1800000000, D = CLOCK_STEP_MAX, FIRST = CLOCK_FIRST_MAX, MAX = INT64_MAX, MIN = INT64_MIN;
    JUDGE("same time", F + 100, F + 100, true, F, CLOCK_TAKE);
    JUDGE("exactly a day later", F + 5 + D, F + 5, true, F, CLOCK_TAKE);
    JUDGE("a day and a second later", F + 6 + D, F + 5, true, F, CLOCK_JUMP);
    JUDGE("exactly a day earlier", F + 5, F + 5 + D, true, F, CLOCK_TAKE);
    JUDGE("a day and a second earlier", F + 4, F + 5 + D, true, F, CLOCK_JUMP);
    JUDGE("the floor itself", F, F + 10, true, F, CLOCK_TAKE);
    JUDGE("a second before the floor", F - 1, F, true, F, CLOCK_TOO_EARLY);
    JUDGE("before the floor, clock unknown", F - 1, 0, false, F, CLOCK_TOO_EARLY);
    JUDGE("clock unknown: the floor", F, 0, false, F, CLOCK_TAKE);
    JUDGE("clock unknown: a century later is a jump", F + 100 * 365 * D, 0, false, F, CLOCK_JUMP);
    JUDGE("clock unknown: up to 30 days after the build", F + FIRST, 0, false, F, CLOCK_TAKE);
    JUDGE("clock unknown: a second more is a jump", F + FIRST + 1, 0, false, F, CLOCK_JUMP);
    MOVED_JUDGE("clock unknown: what the network moved before doesn't matter", F + 5, 0, false, F, D, CLOCK_TAKE);
    JUDGE("clock before the floor counts as unknown", F + 10 * D, F - 1, true, F, CLOCK_TAKE);
    JUDGE("negative clock counts as unknown", F + 10 * D, -1, true, F, CLOCK_TAKE);
    JUDGE("clock far ahead: going back is a jump", F, F + 10 * D, true, F, CLOCK_JUMP);
    JUDGE("largest NTP time (2106)", UINT32_MAX, F, true, F, CLOCK_JUMP);
    JUDGE("network at INT64_MAX", MAX, F, true, F, CLOCK_JUMP);
    JUDGE("network at INT64_MAX, clock unknown", MAX, 0, false, F, CLOCK_JUMP);
    JUDGE("network at INT64_MIN", MIN, F, true, F, CLOCK_TOO_EARLY);
    JUDGE("negative network time", -1, F, true, F, CLOCK_TOO_EARLY);
    JUDGE("clock at INT64_MAX", F, MAX, true, F, CLOCK_JUMP);
    JUDGE("clock at INT64_MAX, network a day before", MAX - D, MAX, true, F, CLOCK_TAKE);
    JUDGE("INT64_MIN to INT64_MAX", MAX, MIN, true, MIN, CLOCK_JUMP);
    JUDGE("INT64_MAX to INT64_MIN", MIN, MAX, true, MIN, CLOCK_JUMP);
    JUDGE("a day from INT64_MIN", MIN + D, MIN, true, MIN, CLOCK_TAKE);
    JUDGE("negative times a day apart", -5 - D, -5, true, MIN, CLOCK_TAKE);
    JUDGE("negative times further apart", -6 - D, -5, true, MIN, CLOCK_JUMP);

    // What the network moved the clock chip before this start counts too
    const int64_t T = F + 100 * D;
    MOVED_JUDGE("moved a day ahead before: no further ahead", T + 1, T, true, F, D, CLOCK_JUMP);
    MOVED_JUDGE("moved a day ahead before: back by a day", T - D, T, true, F, D, CLOCK_TAKE);
    MOVED_JUDGE("moved a day back before: ahead by two is still a jump", T + D + 1, T, true, F, -D, CLOCK_JUMP);
    MOVED_JUDGE("moved a day back before: ahead by a day", T + D, T, true, F, -D, CLOCK_TAKE);
    MOVED_JUDGE("moved half a day, another half", T + D / 2, T, true, F, D / 2, CLOCK_TAKE);
    MOVED_JUDGE("moved half a day, a half and a second", T + D / 2 + 1, T, true, F, D / 2, CLOCK_JUMP);
    MOVED_JUDGE("moved a day: still never more than a day at once", T - D - 1, T, true, F, D, CLOCK_JUMP);
    MOVED_JUDGE("saved value damaged (INT64_MAX): counts as a day", T, T, true, F, MAX, CLOCK_TAKE);
    MOVED_JUDGE("saved value damaged (INT64_MAX): no further ahead", T + 1, T, true, F, MAX, CLOCK_JUMP);
    MOVED_JUDGE("saved value damaged (INT64_MIN): back is a jump", T - 1, T, true, F, MIN, CLOCK_JUMP);
    MOVED_JUDGE("network at INT64_MAX, moved before", MAX, T, true, F, -D, CLOCK_JUMP);
    MOVED("a correction adds up", 100, T + 5, T, true, 105);
    MOVED("back again", 100, T - 100, T, true, 0);
    MOVED("clock started from nothing, or you said yes: 0", D, T + 5, T, false, 0);
    MOVED("never more than a day", D, T + D, T, true, D);
    MOVED("never more than a day back", -D, T - D, T, true, -D);
    MOVED("extremes don't overflow", MAX, MAX, MIN, true, D);
    MOVED("extremes don't overflow, back", MIN, MIN, MAX, true, -D);
    MOVED("a jump ahead counts as a day ahead", 0, T + 5 * D, T, true, D);
    MOVED("a jump back counts as a day back", 0, T - 5 * D, T, true, -D);
    // A hostile network answers a day ahead of the clock chip at every start, and the
    // clock chip keeps what was taken: in all, it gets no more than a day ahead.
    int64_t chip = T, moved = 0;
    for (int start = 0; start < 50; start++) {
        const int64_t net = chip + D;
        if (clock_judge(net, chip, true, F, moved) != CLOCK_TAKE) continue;
        moved = clock_moved(moved, net, chip, true);
        chip = net;
    }
    assert(chip == T + D && moved == D);
    printf("ok   rule a day ahead at each of 50 starts: a day ahead in all\n");
    // the real time brings it back, and then it is free to correct a day again
    assert(clock_judge(T, chip, true, F, moved) == CLOCK_TAKE && clock_moved(moved, T, chip, true) == 0);
    printf("ok   rule then the right time is taken\n");

    struct tm tm = {.tm_year = 127, .tm_mon = 2, .tm_mday = 1, .tm_hour = 12, .tm_min = 34, .tm_sec = 56};
    const int64_t v = timegm(&tm), day = 86400, mar1 = v - 12 * 3600 - 34 * 60 - 56;
    FLOOR("from the version", "20270301.123456", "Jan  1 2030", v);
    FLOOR("from the version, constant", "20270301.123456", NULL, 1803904496);
    // Our builds leave the date out (CONFIG_APP_REPRODUCIBLE_BUILD): it is "".
    FLOOR("from the version, no build date", "20270301.123456", "", 1803904496);
    FLOOR("version of another form, no build date", "1.2.3", "", CLOCK_FLOOR_MIN);
    FLOOR("leap day", "20280229.000000", NULL, 1835395200);
    FLOOR("version before the minimum", "20250101.000000", NULL, CLOCK_FLOOR_MIN);
    FLOOR("no version, no date", NULL, NULL, CLOCK_FLOOR_MIN);
    FLOOR("version of another form: the date, a day less", "1.2.3", "Mar  1 2027", mar1 - day);
    FLOOR("date with a two-digit day", "", "Mar 11 2027", mar1 + 9 * day);
    FLOOR("29 February in no leap year", "20270229.000000", "Mar  1 2027", mar1 - day);
    FLOOR("month 13", "20271301.000000", NULL, CLOCK_FLOOR_MIN);
    FLOOR("hour 24", "20270301.240000", NULL, CLOCK_FLOOR_MIN);
    FLOOR("second 60", "20270301.235960", NULL, CLOCK_FLOOR_MIN);
    FLOOR("not digits", "2027030x.000000", NULL, CLOCK_FLOOR_MIN);
    FLOOR("too long", "20270301.1234567", NULL, CLOCK_FLOOR_MIN);
    FLOOR("no dot", "20270301 123456", NULL, CLOCK_FLOOR_MIN);
    FLOOR("before 1970", "19691231.235959", NULL, CLOCK_FLOOR_MIN);
    FLOOR("unknown month", NULL, "Foo  1 2027", CLOCK_FLOOR_MIN);
    FLOOR("month name across two", NULL, "anF  1 2027", CLOCK_FLOOR_MIN);
    FLOOR("day 32", NULL, "Mar 32 2027", CLOCK_FLOOR_MIN);
    FLOOR("date before the minimum", NULL, "Jan  1 2025", CLOCK_FLOOR_MIN);
    FLOOR("29 February 2100 (no leap year)", "21000229.000000", NULL, CLOCK_FLOOR_MIN);
    FLOOR("29 February 2400 (a leap year)", "24000229.000000", NULL, 13574563200);
    FLOOR("minute 60", "20270301.126000", NULL, CLOCK_FLOOR_MIN);
    FLOOR("date: 29 February in a leap year", NULL, "Feb 29 2028", 1835395200 - day);
    FLOOR("date: 29 February 2100", NULL, "Feb 29 2100", CLOCK_FLOOR_MIN);
    FLOOR("date: day 0", NULL, "Mar  0 2027", CLOCK_FLOOR_MIN);
    FLOOR("date: year 10000", NULL, "Mar  1 10000", CLOCK_FLOOR_MIN);
    FLOOR("date: no year", NULL, "Mar  1", CLOCK_FLOOR_MIN);
    FLOOR("date: a month name too short", NULL, "Ma 1 2027", CLOCK_FLOOR_MIN);
    FLOOR("date: lower case", NULL, "mar  1 2027", CLOCK_FLOOR_MIN);

    SPAN(0, "0 seconds");
    SPAN(1, "1 second");
    SPAN(-1, "1 second");
    SPAN(119, "119 seconds");
    SPAN(120, "2 minutes");
    SPAN(D + 1, "24 hours");
    SPAN(-(D + 1), "24 hours");
    SPAN(2 * D - 1, "47 hours");
    SPAN(2 * D, "2 days");
    SPAN(3 * D + 5, "3 days");
    SPAN(800 * D, "2 years");
    SPAN(MAX, "292471208677 years");
    SPAN(MIN, "292471208677 years");
}

/* ---- Status bar ------------------------------------------------------------ */
// Draw the pieces into a row of code points; fail if two overlap or one leaves the row.
static int status_row(const status_in_t *in, int cols, uint32_t *row, char *line)
{
    status_piece_t p[STATUS_MAX_PIECES];
    const int n = status_layout(in, cols, p);
    for (int c = 0; c < cols; c++) row[c] = 0;
    for (int i = 0; i < n; i++) {
        const char *s = p[i].text;
        int col = p[i].col;
        assert(col >= 0);
        while (*s) {
            assert(col < cols);
            assert(!row[col]);
            row[col++] = render_utf8(&s);
        }
    }
    assert(!row[0] && !row[cols - 1]); // a blank at both ends
    char *o = line;
    for (int c = 0; c < cols; c++) {
        uint32_t cp = row[c] ? row[c] : ' ';
        if (cp < 0x80) *o++ = cp;
        else if (cp < 0x800) { *o++ = 0xc0 | cp >> 6; *o++ = 0x80 | (cp & 63); }
        else { *o++ = 0xe0 | cp >> 12; *o++ = 0x80 | ((cp >> 6) & 63); *o++ = 0x80 | (cp & 63); }
    }
    *o = 0;
    return n;
}

static bool font_has(const font_t *f, uint32_t cp)
{
    for (int i = 0; i < f->nreg; i++) if ((f->cps[2 * i] | f->cps[2 * i + 1] << 8) == (int)cp) return true;
    return false;
}

static void statusbar_unit(void)
{
    static const int COLS[] = {128, 106, 80};
    static const char *const FONTS[] = {"10x20", "12x24", "16x32"};
    const status_in_t calm = {.left = "ssh tab5@hub", .mods = "", .mods_short = "", .clock = "14:05", .zone = "UTC", .wifi = "home-net",
                              .wifi_up = true, .bars = 3, .battery = 87, .vpn = 2};
    status_in_t busy = calm;
    busy.left = "ssh administrator@a-very-long-saved-host-name.example.org:2222";
    busy.wifi = "A very long Wi-Fi network name of 32 ch";
    busy.mods = " CAPS Shift Ctrl Alt Sym";
    busy.mods_short = " ⇪ ⌃ ⌥ Sym";
    busy.charging = true;
    busy.locked = busy.trial = true;
    status_in_t back = busy;
    back.mods = " ↑ 1000 lines back";
    back.mods_short = " ↑1000";
    status_in_t odd = busy; // names with broken UTF-8 and wide, accented letters
    odd.wifi = "Caf\xc3\xa9 \xe2\x82 \xff\xfe net\xc3";
    status_in_t none = {.left = "tab5", .mods = "", .mods_short = "", .clock = "--:--", .zone = "", .wifi = "no Wi-Fi", .battery = -1};
    status_in_t wanted = busy; // all of it, and a program on the server asks for you
    wanted.wanted = true;
    const status_in_t *cases[] = {&calm, &busy, &back, &odd, &none, &wanted};
    static const char *const NAMES[] = {"calm", "busy", "scrolled back", "broken UTF-8", "nothing known", "needs you"};
    uint32_t row[128];
    char line[600];
    for (int w = 0; w < 3; w++) {
        for (int k = 0; k < 6; k++) {
            status_row(cases[k], COLS[w], row, line);
            printf("ok   status bar %3d cols, %-13s |%s|\n", COLS[w], NAMES[k], line);
        }
    }
    // What must always survive, even when the row is full
    uint32_t r[128]; // also used at 128 columns below
    status_row(&busy, 80, r, line);
    assert(strstr(line, "14:05") && strstr(line, "VPN") && strstr(line, "+87%") && strstr(line, "locked") && strstr(line, "⌃"));
    status_row(&calm, 80, r, line);
    assert(strstr(line, "14:05 UTC") && strstr(line, "ssh tab5@hub") && strstr(line, "home-net")); // an ordinary row fits at 80
    status_row(&calm, 128, r, line);
    assert(strstr(line, "ssh tab5@hub") && strstr(line, "home-net") && strstr(line, "14:05 UTC")); // nothing shortened when there is room
    // The "needs you" mark is never dropped, and comes as one piece of its own colour
    for (int w = 0; w < 3; w++) {
        status_piece_t p[STATUS_MAX_PIECES];
        const int n = status_layout(&wanted, COLS[w], p);
        int marks = 0;
        for (int i = 0; i < n; i++) marks += p[i].color == SC_CALL && !strcmp(p[i].text, STATUS_WANTED);
        assert(marks == 1);
        status_row(&calm, COLS[w], row, line);
        assert(!strstr(line, "✻")); // and only when asked for
        const int m = status_layout(&calm, COLS[w], p);
        for (int i = 0; i < m; i++) assert(p[i].color != SC_CALL);
    }
    printf("ok   status bar \"needs you\" mark at all three sizes, also when full\n");
    // The low-battery notice: one piece of its own colour next to the percent,
    // there even in a full row at all three sizes, and only when it is up.
    {
        status_in_t low = wanted;
        low.battery = 9;
        low.charging = false;
        low.battery_low = true;
        for (int w = 0; w < 3; w++) {
            status_piece_t p[STATUS_MAX_PIECES];
            const int n = status_layout(&low, COLS[w], p);
            int notices = 0;
            for (int i = 0; i < n; i++) {
                const bool notice = !strcmp(p[i].text, STATUS_BATTERY_LOW_TEXT);
                notices += notice;
                assert(notice == (p[i].color == SC_ALARM));
            }
            assert(notices == 1);
            status_row(&low, COLS[w], row, line);
            assert(strstr(line, "battery low 9%"));
            low.battery_low = false;
            const int m = status_layout(&low, COLS[w], p);
            for (int i = 0; i < m; i++)
                assert(p[i].color != SC_ALARM);
            low.battery_low = true;
        }
        // Narrower: it goes last of all, after the keys; the percent stays.
        int gone_at = 0, keys_gone_at = 0;
        for (int cols = 128; cols >= 30; cols--) {
            status_row(&low, cols, row, line);
            const bool there = strstr(line, "battery low") != NULL;
            assert(strstr(line, "9%") && (!there || !gone_at));
            if (!there && !gone_at) gone_at = cols;
            if (!strstr(line, "Sym") && !keys_gone_at) keys_gone_at = cols;
        }
        assert(gone_at && keys_gone_at && gone_at < keys_gone_at);
        printf("ok   status bar low-battery notice, also when full; gone last, at %d\n", gone_at);
    }
    // When the notice comes: at 10 % or less without a charger, once, and
    // again only after a charge above 10 %.
    {
        bool warned = false;
        assert(!status_battery_warn(&warned, 50, false));
        assert(!status_battery_warn(&warned, 11, false));
        assert(status_battery_warn(&warned, 10, false)); // the threshold
        // Once
        assert(!status_battery_warn(&warned, 10, false));
        assert(!status_battery_warn(&warned, 9, false));
        // A reading that wanders over 10 % is no charge
        assert(!status_battery_warn(&warned, 11, false));
        assert(!status_battery_warn(&warned, 10, false));
        // A charger, but not above 10 %
        assert(!status_battery_warn(&warned, 9, true));
        assert(!status_battery_warn(&warned, 9, false));
        // Charged above it: it comes again
        assert(!status_battery_warn(&warned, 11, true));
        assert(status_battery_warn(&warned, 10, false));
        bool fresh = false;
        assert(!status_battery_warn(&fresh, 5, true)); // charging at 5 %: nothing to warn about
        assert(status_battery_warn(&fresh, 5, false)); // but the charger came off before any charge
        assert(!status_battery_warn(&fresh, 0, false));
        printf("ok   status bar low-battery notice: at 10 %%, once, again after a charge\n");
    }
    // Narrower and narrower: what gives way goes in the order statusbar.c says, and
    // stays gone. The mark that a program asks for you, and the clock, stay to the end.
    {
        // The Wi-Fi name, the zone, the lock and trial marks, the keys
        static const char *const ORDER[] = {"A ver", "UTC", "locked", "Sym"};
        int gone_at[4] = {0};
        for (int cols = 128; cols >= 30; cols--) { // the promise in statusbar.h
            status_row(&wanted, cols, row, line);
            assert(strstr(line, "✻") && strstr(line, "14:05"));
            for (int i = 0; i < 4; i++) {
                const bool there = strstr(line, ORDER[i]) != NULL;
                if (!there && !gone_at[i]) gone_at[i] = cols;
                assert(!there || !gone_at[i]); // once gone, it stays gone
            }
        }
        for (int i = 1; i < 4; i++)
            assert(gone_at[i] && gone_at[i] < gone_at[i - 1]);
        printf("ok   status bar gives way in order, 128 to 30 columns (%d, %d, %d, %d)\n",
               gone_at[0], gone_at[1], gone_at[2], gone_at[3]);
    }
    assert(status_bars(-40) == 4 && status_bars(-60) == 3 && status_bars(-70) == 2 && status_bars(-90) == 1);
    // The Wi-Fi screen once had thresholds of its own and showed 3 bars where the bottom row had 2
    for (int rssi = -100; rssi <= -20; rssi++) {
        const char *p = status_bars_text(rssi);
        int bars = 0, cols = 0;
        for (; *p; cols++)
            bars += render_utf8(&p) != ' ';
        if (bars != status_bars(rssi) || cols != 4) {
            printf("FAIL Wi-Fi screen at %d dBm: \"%s\", the bottom row shows %d\n", rssi,
                   status_bars_text(rssi), status_bars(rssi));
            exit(1);
        }
    }
    printf("ok   the Wi-Fi screen shows as many bars as the bottom row\n");
    // Every character we use is in all three fonts
    static const char *const USED = "0123456789:+%-.@ ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_/~…▂▄▆█↑⇧⇪⌃⌥✻";
    for (int f = 0; f < 3; f++) {
        char path[400];
        snprintf(path, sizeof(path), "%.*s/../main/fonts/term%s.bin", (int)(strrchr(__FILE__, '/') - __FILE__), __FILE__, FONTS[f]);
        FILE *fp = fopen(path, "rb");
        assert(fp);
        static uint8_t data[300000];
        assert(fread(data, 1, sizeof(data), fp) > 100);
        fclose(fp);
        font_t ft;
        assert(font_open(&ft, data));
        for (const char *p = USED; *p;) { const uint32_t cp = render_utf8(&p); assert(cp == ' ' || font_has(&ft, cp)); }
        printf("ok   status bar characters are all in the %s font\n", FONTS[f]);
    }
}

/* ---- Typing over USB (usbkeys.c) ------------------------------------------ */
// The keys that bytes from USB give, as text: "a<Enter>C-c". quiet: then 30 ms
// pass with nothing more.
static const char *usb_keys(usbkeys_t *u, const char *bytes, size_t n, bool quiet)
{
    static const char *const NAMES[] = {
        [KEY_ENTER] = "<Enter>", [KEY_TAB] = "<Tab>",   [KEY_BACKSPACE] = "<BS>",
        [KEY_ESC] = "<Esc>",     [KEY_DEL] = "<Del>",   [KEY_UP] = "<Up>",
        [KEY_DOWN] = "<Down>",   [KEY_LEFT] = "<Left>", [KEY_RIGHT] = "<Right>",
        [KEY_HOME] = "<Home>",   [KEY_END] = "<End>",   [KEY_PGUP] = "<PgUp>",
        [KEY_PGDN] = "<PgDn>"};
    static char out[200];
    out[0] = 0;
    key_event_t k;
    for (size_t i = 0; i < n + quiet; i++) {
        const usbkeys_result_t r = i < n                  ? usbkeys_byte(u, (uint8_t)bytes[i], &k)
                                   : usbkeys_quiet(u, &k) ? USBKEYS_KEY
                                                          : USBKEYS_NOTHING;
        if (r == USBKEYS_DUMP) strcat(out, "<dump>");
        if (r != USBKEYS_KEY) continue;
        if (k.mods & MOD_CTRL) strcat(out, "C-");
        if (k.mods & MOD_ALT) strcat(out, "M-");
        if (k.mods & MOD_SHIFT) strcat(out, "S-");
        if (k.code == KEY_CHAR)
            sprintf(out + strlen(out), "%c", (char)k.cp);
        else
            strcat(out, k.code < sizeof(NAMES) / sizeof(*NAMES) && NAMES[k.code] ? NAMES[k.code]
                                                                                 : "<?>");
    }
    return out;
}
#define USB(what, bytes, want) USB_QUIET(what, bytes, false, want)
#define USB_QUIET(what, bytes, quiet, want)                              \
    do {                                                                 \
        usbkeys_t u = {0};                                               \
        const char *got = usb_keys(&u, bytes, sizeof(bytes) - 1, quiet); \
        if (strcmp(got, want)) {                                         \
            printf("FAIL usb %s: %s, not %s\n", what, got, want);        \
            exit(1);                                                     \
        }                                                                \
        printf("ok   usb %s\n", what);                                   \
    } while (0)

static void usbkeys_unit(void)
{
    USB("letters", "ab", "ab");
    USB("CR is Enter", "a\r", "a<Enter>");
    USB("LF is Enter", "a\n", "a<Enter>");
    USB("CR LF is one Enter", "a\r\nb", "a<Enter>b");
    USB("CR LF twice: two Enters", "\r\n\r\n", "<Enter><Enter>");
    USB("CR CR: two Enters", "\r\r", "<Enter><Enter>");
    USB("LF LF: two Enters", "\n\n", "<Enter><Enter>");
    USB("LF CR: two Enters", "\n\r", "<Enter><Enter>");
    USB("ESC CR is Alt+Enter, LF after it an Enter", "\x1b\r\n", "M-<Enter><Enter>");
    usbkeys_t u = {0};
    usb_keys(&u, "\r", 1, false);
    if (strcmp(usb_keys(&u, "\n", 1, false), "")) {
        printf("FAIL usb CR and LF in two reads: two Enters\n");
        exit(1);
    }
    printf("ok   usb CR LF in two reads is one Enter\n");
    USB("Up, Ctrl+Right", "\x1b[A\x1b[1;5C", "<Up>C-<Right>");
    USB("Home and End in application mode", "\x1bOH\x1bOF", "<Home><End>");
    USB("Del, PgUp, PgDn", "\x1b[3~\x1b[5~\x1b[6~", "<Del><PgUp><PgDn>");
    USB("an unknown sequence: nothing", "\x1b[2~x", "x");
    USB("Alt+x", "\x1bx", "M-x");
    USB_QUIET("a lone ESC is Esc after a pause", "\x1b", true, "<Esc>");
    USB_QUIET("no Esc while nothing waits", "a", true, "a");
    USB("Ctrl+C, Ctrl+\\ and Ctrl+Space", "\x03\x1c\x00", "C-cC-\\C- ");
    USB("Tab, Backspace (DEL and BS)", "\t\x7f\b", "<Tab><BS><BS>");
    USB("Ctrl+T asks for the screen as text", "\x14", "<dump>");
    USB("bytes above 127: nothing", "\x80\xc3\xa9", "");
    // xterm's modifier number is 1 + Shift 1 + Alt 2 + Ctrl 4
    USB("Shift, Alt, Ctrl and all three with arrows", "\x1b[1;2A\x1b[1;3B\x1b[1;5D\x1b[1;8C",
        "S-<Up>M-<Down>C-<Left>C-M-S-<Right>");
    USB("modifier 1 is none", "\x1b[1;1H\x1bO1;1F", "<Home><End>");
    USB("Ctrl+Del, Shift+PgUp", "\x1b[3;5~\x1b[5;2~", "C-<Del>S-<PgUp>");
    USB("a modifier of three digits: only the bits we know", "\x1b[1;133A", "C-<Up>");
    USB("a number of many digits: no overflow, nothing", "\x1b[99999999999999999993~x", "x");
    USB("~ with no number: nothing", "\x1b[~x", "x");
    USB("ESC [ and a letter we don't know: nothing, then typing goes on", "\x1b[Zq", "q");
    USB("Ctrl+A, Ctrl+Z, Ctrl+] ^ _", "\x01\x1a\x1d\x1e\x1f", "C-aC-zC-]C-^C-_");
    USB("Alt+Ctrl+\\ stays the byte", "\x1b\x1c", "M-\x1c");
    USB("ESC O is a sequence, not Alt+O", "\x1bOA", "<Up>");
    USB_QUIET("ESC ESC: Alt+ESC, then no Esc after the pause", "\x1b\x1b", true, "M-\x1b");
    USB_QUIET("ESC [ and a pause: nothing", "\x1b[", true, "");
}

/* ---- The RX8130 clock chip's registers (components/rx8130/rx8130_decode.c) ---- */
#define RTC(what, want, ...)                       \
    do {                                           \
        const uint8_t r[7] = {__VA_ARGS__};        \
        struct tm t;                               \
        if (rx8130_decode_time(r, &t) != (want)) { \
            printf("FAIL clock chip %s\n", what);  \
            exit(1);                               \
        }                                          \
        printf("ok   clock chip %s\n", what);      \
    } while (0)

static void rtc_unit(void)
{
    // seconds, minutes, hours, weekday (one bit per day), day, month, year (2000 + it)
    const uint8_t r[7] = {0x45, 0x59, 0x23, 0x10, 0x31, 0x12, 0x26};
    struct tm t;
    assert(rx8130_decode_time(r, &t) && t.tm_sec == 45 && t.tm_min == 59 && t.tm_hour == 23 &&
           t.tm_wday == 4 && t.tm_mday == 31 && t.tm_mon == 11 && t.tm_year == 126);
    printf("ok   clock chip 2026-12-31 23:59:45\n");
    RTC("ignores the top bit of the seconds", true, 0x80, 0x00, 0x00, 0x01, 0x01, 0x01, 0x00);
    RTC("29 February in a leap year", true, 0x00, 0x00, 0x00, 0x01, 0x29, 0x02, 0x28);
    RTC("29 February in another year", false, 0x00, 0x00, 0x00, 0x01, 0x29, 0x02, 0x27);
    RTC("31 April", false, 0x00, 0x00, 0x00, 0x01, 0x31, 0x04, 0x27);
    RTC("60 seconds", false, 0x60, 0x00, 0x00, 0x01, 0x01, 0x01, 0x27);
    RTC("24 hours", false, 0x00, 0x00, 0x24, 0x01, 0x01, 0x01, 0x27);
    RTC("month 0", false, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x27);
    RTC("month 13", false, 0x00, 0x00, 0x00, 0x01, 0x01, 0x13, 0x27);
    RTC("day 0", false, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x27);
    // A digit above 9 in any field: some still give a number in range (0x1A minutes is "20")
    RTC("seconds digit above 9", false, 0x0A, 0x00, 0x00, 0x01, 0x01, 0x01, 0x27);
    RTC("minutes digit above 9", false, 0x00, 0x1A, 0x00, 0x01, 0x01, 0x01, 0x27);
    RTC("hours digit above 9", false, 0x00, 0x00, 0x0A, 0x01, 0x01, 0x01, 0x27);
    RTC("day digit above 9", false, 0x00, 0x00, 0x00, 0x01, 0x1A, 0x01, 0x27);
    RTC("month digit above 9", false, 0x00, 0x00, 0x00, 0x01, 0x01, 0x0A, 0x27);
    RTC("year digit above 9", false, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x2A);
    // No range check catches the year's tens (found by test/libfuzzer/rtc.c)
    RTC("year's tens above 9 (2100)", false, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0xA0);
    RTC("2099", true, 0x00, 0x00, 0x00, 0x01, 0x31, 0x12, 0x99);
    RTC("60 minutes", false, 0x00, 0x60, 0x00, 0x01, 0x01, 0x01, 0x27);
    RTC("29 February 2000 (every 400 years a leap year)", true, 0x00, 0x00, 0x00, 0x01, 0x29, 0x02,
        0x00);
    // The weekday is not checked, only read: no bit is Sunday, more than one the first
    const uint8_t days[][2] = {{0x00, 0}, {0x40, 6}, {0x41, 0}, {0x0C, 2}, {0x80, 0}};
    for (size_t i = 0; i < sizeof(days) / sizeof(days[0]); i++) {
        const uint8_t w[7] = {0x00, 0x00, 0x00, days[i][0], 0x01, 0x01, 0x27};
        assert(rx8130_decode_time(w, &t) && t.tm_wday == days[i][1]);
    }
    printf("ok   clock chip weekday bits: none, Saturday, several, the unused top bit\n");
}

/* ---- user@host:port (target.h) ----------------------------------------------------- */
static void target_unit(void)
{
    char user[TARGET_USER_MAX + 1], host[TARGET_HOST_MAX + 1], long_host[100], arg[300];
    int port;
#define TARGET(what, text, want, want_user, want_host, want_port) do { \
        const target_error_t e = target_split(text, user, host, &port); \
        const bool ok = e == (want) && ((want) != TARGET_OK || (!strcmp(user, want_user) && !strcmp(host, want_host) && port == (want_port))); \
        if (!ok) { printf("FAIL target %s: %d, \"%s\" \"%s\" %d\n", what, e, user, host, port); exit(1); } \
        printf("ok   target %s\n", what); } while (0)
    TARGET("user@host", "me@box", TARGET_OK, "me", "box", 22);
    TARGET("user@host:port", "me@box.example:2222", TARGET_OK, "me", "box.example", 2222);
    TARGET("no user: asked for", "box:22", TARGET_OK, "", "box", 22);
    TARGET("empty user", "@box", TARGET_OK, "", "box", 22);
    TARGET("port 0", "me@box:0", TARGET_BAD, "", "", 0);
    TARGET("port 65536", "me@box:65536", TARGET_BAD, "", "", 0);
    TARGET("port with a tail", "me@box:22x", TARGET_BAD, "", "", 0);
    TARGET("no port after the colon", "me@box:", TARGET_BAD, "", "", 0);
    TARGET("port 65535", "me@box:65535", TARGET_OK, "me", "box", 65535);
    memset(arg, 'u', 32);
    strcpy(arg + 32, "@box");
    TARGET("a user of 32 characters", arg, TARGET_OK, "uuuuuuuuuuuuuuuuuuuuuuuuuuuuuuuu", "box", 22);
    memset(arg, 'u', 33);
    strcpy(arg + 33, "@box");
    TARGET("a user of 33 characters: refused, not cut", arg, TARGET_USER_TOO_LONG, "", "", 0);
    memset(long_host, 'h', 64);
    long_host[64] = '\0';
    snprintf(arg, sizeof(arg), "me@%s:2222", long_host);
    TARGET("a host of 64 characters", arg, TARGET_OK, "me", long_host, 2222);
    snprintf(arg, sizeof(arg), "me@%sh:2222", long_host);
    TARGET("a host of 65 characters: refused, port not lost", arg, TARGET_HOST_TOO_LONG, "", "", 0);
    snprintf(arg, sizeof(arg), "me@%sh", long_host);
    TARGET("a host of 65 characters, no port", arg, TARGET_HOST_TOO_LONG, "", "", 0);
    snprintf(arg, sizeof(arg), "%s%s%s", long_host, long_host, long_host);
    TARGET("a very long host, no user", arg, TARGET_HOST_TOO_LONG, "", "", 0);
#undef TARGET
}

/* ---- Touch: drag to scroll, tap to go back (gesture.c) -------------------- */
#define GEST(what, cond) do { if (!(cond)) { printf("FAIL touch %s\n", what); exit(1); } printf("ok   touch %s\n", what); } while (0)

// The panel point under landscape (x, y): where render.c draws that pixel.
static void panel_point(int x, int y, bool flip, int *px, int *py)
{
    static uint16_t fb[PANEL_W * PANEL_H];
    memset(fb, 0, sizeof(fb));
    render_fill(fb, flip, x, y, 1, 1, 0xffff);
    for (int i = 0; i < PANEL_W * PANEL_H; i++) {
        if (fb[i]) { *px = i % PANEL_W; *py = i / PANEL_W; return; }
    }
    assert(0);
}

// A finger put down at landscape (x, y0), moved in steps to y1, and lifted:
// the lines it scrolled in all, and whether it was a tap.
static int drag(bool flip, int cell_h, int x, int y0, int y1, int steps, uint32_t ms, bool *tap)
{
    gesture_t g = {0};
    int px, py, lines = 0;
    for (int i = 0; i <= steps; i++) {
        panel_point(x, y0 + (y1 - y0) * i / (steps ? steps : 1), flip, &px, &py);
        lines += gesture_feed(&g, 1, px, py, flip, cell_h, 1000 + ms * i / (steps ? steps : 1)).lines;
    }
    const gesture_out_t up = gesture_feed(&g, 0, 0, 0, flip, cell_h, 1000 + ms);
    if (tap) *tap = up.tap;
    return lines + up.lines;
}

static void gesture_unit(void)
{
    // The way back from render.c's picture to the landscape point, at the corners and inside
    static const int XS[] = {0, 1, 640, SCREEN_W - 1}, YS[] = {0, 1, 360, SCREEN_H - 1};
    for (int f = 0; f < 2; f++) {
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 4; j++) {
                int px, py, x, y;
                panel_point(XS[i], YS[j], f, &px, &py);
                gesture_landscape(px, py, f, &x, &y);
                assert(x == XS[i] && y == YS[j]);
            }
        }
    }
    int x, y;
    gesture_landscape(-5, 99999, false, &x, &y);
    assert(x >= 0 && x < SCREEN_W && y >= 0 && y < SCREEN_H);
    GEST("panel to landscape as render.c draws, also flipped, and kept on the glass", true);

    bool tap;
    static const int CELL[] = {20, 24, 32}; // the three fonts
    for (int f = 0; f < 2; f++) {
        for (int c = 0; c < 3; c++) {
            const int h = CELL[c];
            assert(drag(f, h, 600, 100, 100 + 5 * h, 10, 500, &tap) == 5 && !tap);
            assert(drag(f, h, 600, 100 + 5 * h, 100, 10, 500, &tap) == -5 && !tap);
            assert(drag(f, h, 600, 100, 100 + 5 * h, 100, 500, &tap) == 5);  // slowly, a pixel or so at a time
            assert(drag(f, h, 600, 100, 100 + 5 * h + h - 1, 1, 100, &tap) == 5); // part of a line is not scrolled
            assert(drag(f, h, 600, 100, 100 + 3 * h, 1, 100, &tap) == 3);  // quickly, one reading
        }
    }
    GEST("drag down 5 lines: 5 back, up: 5 forward, at all three font sizes, slow or quick, flipped or not", true);

    // The text follows the finger: half a line more, and the next whole one comes
    gesture_t g = {0};
    int px, py, sum = 0;
    panel_point(600, 100, false, &px, &py);
    sum += gesture_feed(&g, 1, px, py, false, 24, 0).lines;
    panel_point(600, 136, false, &px, &py);
    sum += gesture_feed(&g, 1, px, py, false, 24, 20).lines;
    GEST("a line and a half: one line", sum == 1);
    panel_point(600, 148, false, &px, &py);
    sum += gesture_feed(&g, 1, px, py, false, 24, 40).lines;
    GEST("and half a line more: two", sum == 2);
    panel_point(600, 100, false, &px, &py);
    sum += gesture_feed(&g, 1, px, py, false, 24, 60).lines;
    GEST("back to where it began: none", sum == 0);
    GEST("and lifting it there is no tap", !gesture_feed(&g, 0, 0, 0, false, 24, 80).tap);

    assert(drag(false, 24, 600, 300, 300, 3, 150, &tap) == 0 && tap);
    GEST("a short touch is a tap", tap);
    assert(drag(true, 24, 600, 300, 300 + GESTURE_TAP_SLOP, 3, 150, &tap) == 0 && tap);
    GEST("a finger may wander a little", tap);
    drag(false, 24, 600, 300, 300 + GESTURE_TAP_SLOP + 1, 3, 150, &tap);
    GEST("a little further: no tap", !tap);
    drag(false, 24, 600, 300, 300, 3, GESTURE_TAP_MS + 1, &tap);
    GEST("held too long: no tap", !tap);

    // The status bar's row: the bottom cell_h pixels of the landscape picture
    for (int f = 0; f < 2; f++) {
        GEST(f ? "on the status bar (flipped): nothing" : "on the status bar: nothing",
             drag(f, 32, 600, SCREEN_H - 32, SCREEN_H - 32 - 6 * 32, 6, 300, &tap) == 0 && !tap);
        drag(f, 32, 600, SCREEN_H - 2, SCREEN_H - 2, 2, 100, &tap);
        assert(!tap);
        assert(drag(f, 32, 600, SCREEN_H - 33, SCREEN_H - 33 - 2 * 32, 2, 100, &tap) == -2); // the row above is the terminal's
    }

    // Two fingers: nothing more for that touch, also once one is lifted
    g = (gesture_t){0};
    sum = 0;
    panel_point(600, 100, false, &px, &py);
    sum += gesture_feed(&g, 1, px, py, false, 20, 0).lines;
    sum += gesture_feed(&g, 2, px, py, false, 20, 20).lines;
    panel_point(600, 300, false, &px, &py);
    sum += gesture_feed(&g, 2, px, py, false, 20, 40).lines;
    sum += gesture_feed(&g, 1, px, py, false, 20, 60).lines;
    GEST("two fingers: no scrolling", sum == 0);
    GEST("and no tap", !gesture_feed(&g, 0, 0, 0, false, 20, 80).tap);
    GEST("the next touch counts again", drag(false, 20, 600, 100, 160, 3, 100, &tap) == 3);

    // Upside down, the same finger movement on the glass scrolls the other way:
    // what matters is the picture, which is turned too.
    g = (gesture_t){0};
    sum = gesture_feed(&g, 1, 300, 640, false, 20, 0).lines + gesture_feed(&g, 1, 360, 640, false, 20, 20).lines;
    gesture_t h = {0};
    const int flipped = gesture_feed(&h, 1, 300, 640, true, 20, 0).lines + gesture_feed(&h, 1, 360, 640, true, 20, 20).lines;
    GEST("flipped: the same movement on the glass scrolls the other way", sum == 3 && flipped == -3);
}

/* ---- "Claude needs you": OSC 9 and OSC 777 (term.c) ------------------------ */
static char s_screen_text[8192];
static void collect(const char *line, void *arg)
{
    strncat(s_screen_text, line, sizeof(s_screen_text) - strlen(s_screen_text) - 2);
    strcat(s_screen_text, "\n");
}
static const char *screen_text(void) { s_screen_text[0] = 0; term_dump_text(collect, NULL); return s_screen_text; }
#define TW(s) term_write(s, sizeof(s) - 1)
#define ATTN(what, cond) do { \
        if (!(cond)) { printf("FAIL attention %s\n", what); exit(1); } \
        printf("ok   attention %s\n", what); } while (0)

static void attention_unit(void)
{
    // The exact bytes the hub sends; T counts milliseconds as the Tab5 would.
    static const char CLAUDE[] = "\x1b]9;Claude\x1b\\";
    uint32_t t = 500000;
    char out[64];
    const key_event_t key = {.code = KEY_CHAR, .cp = 'x'};
    TW("\x1b[2J\x1b[H");
    ATTN("off at the start", !term_attention(t));
    TW("before");
    TW(CLAUDE);
    TW("after");
    ATTN("OSC 9 puts the mark on", term_attention(t));
    ATTN("its text is not on the screen", strstr(screen_text(), "beforeafter") && !strstr(s_screen_text, "Claude"));
    ATTN("nothing is sent back", term_read_output(out, sizeof(out)) == 0);
    term_key(&key);
    term_discard_output();
    ATTN("a key takes it off", !term_attention(t += 1000));

    TW("\x1b]777;notify;Claude;Done\x07");
    ATTN("OSC 777 puts it on too", term_attention(t += 1000));
    ATTN("its text is not on the screen either", !strstr(screen_text(), "Claude") && !strstr(s_screen_text, "Done"));
    term_reset();
    ATTN("term_reset() takes it off (the session ended)", !term_attention(t += 1000));

    TW("\x1b]2;Claude title\x07\x1b]0;x\x1b\\\x1b]1;y\x07\x1b]52;c;Q2xhdWRl\x07\x1b]8;;http://x\x07\x1b]99;z\x07\x1b]90;z\x07\x1b]7;z\x07");
    ATTN("OSC 0, 1, 2, 7, 8, 52, 90 and 99 don't", !term_attention(t += 1000));
    ATTN("and nothing of them is on the screen", !strstr(screen_text(), "Claude") && !strstr(s_screen_text, "http"));
    TW("\x1b]9;Claude\x18"); // cancelled before its end: no request
    ATTN("a sequence broken off with CAN doesn't", !term_attention(t += 1000));
    TW("\x1b]9;Claude\x1b[0m"); // ESC then not '\': broken off too
    ATTN("nor one ended by another escape sequence", !term_attention(t += 1000));

    // Split between two reads from the network, at every possible place
    for (size_t cut = 1; cut < sizeof(CLAUDE) - 1; cut++) {
        term_write(CLAUDE, cut);
        if (term_attention(t += 1000)) { printf("FAIL attention on after %zu of 12 bytes\n", cut); exit(1); }
        term_write(CLAUDE + cut, sizeof(CLAUDE) - 1 - cut);
        if (!term_attention(t += 1000)) { printf("FAIL attention split after byte %zu\n", cut); exit(1); }
        term_key(&key);
    }
    term_discard_output();
    ATTN("split across two term_write() calls, at each of the 11 places", true);
    TW("\x1b]9;");
    TW("Claude");
    TW("\x1b");
    TW("\\");
    ATTN("split into four pieces, ESC and \\ apart", term_attention(t += 1000));
    term_key(&key);
    term_discard_output();

    // A flood: a thousand requests, with a key after each. The mark goes on at
    // most once a second, and a request that came too soon is shown later.
    int on = 0;
    t += 1000;
    for (int i = 0; i < 1000; i++) {
        TW(CLAUDE);
        on += term_attention(t + i); // a thousand within one second
        term_key(&key);
    }
    term_discard_output();
    ATTN("a flood within a second puts it on once", on == 1);
    TW(CLAUDE);
    ATTN("the next too soon waits", !term_attention(t + 999));
    ATTN("and is shown when the second is over", term_attention(t + 1000));
    t += 1000;
    for (int i = 0; i < 100; i++) TW(CLAUDE);
    ATTN("many while it is on keep it on", term_attention(t + 10));
    term_key(&key);
    ATTN("and one key still takes it off", !term_attention(t + 20));
    term_discard_output();
    t += 5000;
    TW("\x1b]9;Claude\x1b\\\x1b]9;Claude\x1b\\");
    term_key(&key); // they all came before this key: answered
    ATTN("a key also drops a request still waiting", !term_attention(t));
    term_discard_output();

    // The bell, as tmux passes it on. The last key went at t (just above).
    t += 5000;
    TW("before\aafter"); // \a is BEL
    ATTN("a bell after two quiet seconds puts the mark on", term_attention(t));
    ATTN("and rings nowhere else: nothing on the screen or sent back",
         strstr(screen_text(), "beforeafter") && term_read_output(out, sizeof(out)) == 0);
    term_key(&key);
    term_discard_output();
    ATTN("a key takes it off, as after OSC 9", !term_attention(t += 10));
    TW("\x07"); // a shell's answer to a Tab that found nothing
    ATTN("a bell right after a key doesn't", !term_attention(t += 300));
    ATTN("not even later: it was an answer to the key", !term_attention(t += 5000));
    t += 1000;
    TW("\x07");
    ATTN("but one two seconds after the key does", term_attention(t));
    term_key(&key);
    term_discard_output();
    TW("\x07");
    ATTN("a key and a bell after it, seen together later, are an answer too",
         !term_attention(t += 5000));
    TW("\x07");
    term_key(&key);
    term_discard_output();
    ATTN("a bell rung before a key is answered by it", !term_attention(t += 5000));
    t += 5000;
    on = 0;
    for (int i = 0; i < 1000; i++) {
        TW("\x07\x07\x07");
        on += term_attention(t + i);
        term_key(&key);
        term_attention(t + i); // the key is seen
        t += 2000;             // and the next bell comes two seconds later
    }
    term_discard_output();
    ATTN("a bell after each quiet spell puts it on each time", on == 1000);
    t += 5000;
    TW("\x07");
    term_reset();
    ATTN("term_reset() drops a bell still waiting", !term_attention(t));
    TW("\x1b]2;title\x07\x1b]0;x\x07");
    ATTN("the BEL that ends an OSC is not a bell of its own", !term_attention(t + 5000));
}

/* ---- Drawing cells into the frame buffer (render.c) -------------------------
 * A font made here, small enough to know every pixel: 4 x 5 cells, so a glyph
 * column is 3 bytes and its last nibble is padding. Each glyph is a table of
 * grey levels (0 to 15) by column and row, which is also what the test expects
 * to find on the "glass", read back through its own picture of where a landscape
 * pixel lives (the same one gesture_unit() relies on, written out again). */
#define FW 4
#define FH 5
enum { G_A, G_B, G_UNKNOWN, G_B_BOLD, G_COUNT };
static uint8_t s_level[G_COUNT][FW][FH];
static uint8_t s_fontdata[24 + G_COUNT * FW * 3];

static void put16(uint8_t *p, unsigned v)
{
    p[0] = v & 255;
    p[1] = v >> 8;
}

static void make_font(font_t *f)
{
    for (int gx = 0; gx < FW; gx++)
        for (int gy = 0; gy < FH; gy++) {
            s_level[G_A][gx][gy] =
                (gx * 3 + gy * 5 + 1) % 16; // no symmetry: a transposed or mirrored draw shows
            s_level[G_B][gx][gy] = 15;      // solid
            s_level[G_UNKNOWN][gx][gy] = gx == gy ? 15 : 0;          // a diagonal
            s_level[G_B_BOLD][gx][gy] = gx == 0 && gy == 0 ? 15 : 0; // one dot
        }
    uint8_t *d = s_fontdata;
    memcpy(d, "T5FN0001", 8);
    put16(d + 8, FW);
    put16(d + 10, FH);
    put16(d + 12, 3);
    put16(d + 14, 1);
    put16(d + 16, 'A');
    put16(d + 18, 'B');
    put16(d + 20, 0xfffd);
    put16(d + 22, 'B');
    uint8_t *g = d + 24;
    for (int i = 0; i < G_COUNT; i++)
        for (int gx = 0; gx < FW; gx++, g += 3)
            for (int gy = 0; gy < FH; gy++)
                g[gy >> 1] |= s_level[i][gx][gy] << (gy & 1 ? 4 : 0);
    assert(font_open(f, d));
}

// Where landscape (x, y) is in the portrait panel's memory.
static const uint16_t *glass(bool flip, int x, int y);

static uint16_t s_fb[PANEL_W * PANEL_H];
#define FB_N (sizeof(s_fb) / sizeof(s_fb[0]))
static const uint16_t *glass(bool flip, int x, int y)
{
    return flip ? &s_fb[x * PANEL_W + (PANEL_W - 1 - y)] : &s_fb[(PANEL_H - 1 - x) * PANEL_W + y];
}

// The colour a/15 of the way from bg to fg, per channel, rounded.
static uint16_t shade(uint16_t fg, uint16_t bg, int a)
{
    const int r = ((fg >> 11) * a + (bg >> 11) * (15 - a) + 7) / 15;
    const int g = ((fg >> 5 & 63) * a + (bg >> 5 & 63) * (15 - a) + 7) / 15;
    const int b = ((fg & 31) * a + (bg & 31) * (15 - a) + 7) / 15;
    return r << 11 | g << 5 | b;
}

#define REND(what, cond)                      \
    do {                                      \
        if (!(cond)) {                        \
            printf("FAIL render %s\n", what); \
            exit(1);                          \
        }                                     \
        printf("ok   render %s\n", what);     \
    } while (0)
#define OUTSIDE 0x1234 // what the frame buffer holds before drawing: must survive outside the cell

static void clear_fb(void)
{
    for (size_t i = 0; i < FB_N; i++)
        s_fb[i] = OUTSIDE;
}

// A cell was drawn from glyph (G_*; -1: none, so only background); paint() may
// replace what is expected at a pixel (a line over it). True if the pixels in the
// cell are exactly that and the ring of pixels around it was left alone.
typedef uint16_t (*paint_fn)(int gx, int gy, uint16_t expected);
static bool cell_is(bool flip, int x, int y, int glyph, uint16_t fg, uint16_t bg, paint_fn paint)
{
    for (int px = x - 2; px < x + FW + 2; px++)
        for (int py = y - 2; py < y + FH + 2; py++) {
            if (px < 0 || py < 0 || px >= SCREEN_W || py >= SCREEN_H) continue;
            const bool inside = px >= x && px < x + FW && py >= y && py < y + FH;
            uint16_t want = OUTSIDE;
            if (inside) {
                want = glyph < 0 ? bg : shade(fg, bg, s_level[glyph][px - x][py - y]);
                if (paint) want = paint(px - x, py - y, want);
            }
            if (*glass(flip, px, py) != want) {
                printf("  pixel (%d,%d) is %04x, not %04x\n", px, py, *glass(flip, px, py), want);
                return false;
            }
        }
    return true;
}

static void draw(bool flip, const font_t *f, int x, int y, uint32_t cp, uint8_t attr, uint16_t fg,
                 uint16_t bg, int cursor)
{
    clear_fb();
    const cell_t c = {.cp = cp, .fg = fg, .bg = bg, .attr = attr};
    render_cell(s_fb, flip, f, x, y, &c, cursor);
}

static const uint16_t FG = 0xf81f, BG = 0x07e0;

static uint16_t p_underline(int gx, int gy, uint16_t e)
{
    return gy == 3 ? FG : e;
}
static uint16_t p_underline_bg(int gx, int gy, uint16_t e)
{
    return gy == 3 ? BG : e;
}
static uint16_t p_strike(int gx, int gy, uint16_t e)
{
    return gy == 2 ? FG : e;
}
static uint16_t p_both(int gx, int gy, uint16_t e)
{
    return gy == 2 || gy == 3 ? FG : e;
}
static uint16_t p_cursor_line(int gx, int gy, uint16_t e)
{
    return gy >= 2 ? FG : e;
}
static uint16_t p_cursor_bar(int gx, int gy, uint16_t e)
{
    return gx < 2 ? FG : e;
}

static void render_unit(void)
{
    font_t f;
    make_font(&f);
    uint8_t bad[sizeof(s_fontdata)];
    memcpy(bad, s_fontdata, sizeof(bad));
    bad[7] = '2';
    font_t junk;
    REND("a file with another version number is not a font", !font_open(&junk, bad));
    REND("the font's size and glyph counts are read",
         f.w == FW && f.h == FH && f.nreg == 3 && f.nbold == 1 && f.glyph_bytes == FW * 3);
    REND("the shade table's rounding, by hand: 4/15 of the way from black to white",
         shade(0xffff, 0, 4) == 0x4228);

    for (int flip = 0; flip <= 1; flip++) {
        char what[96];
#define CHECK(text, cond)                                                           \
    do {                                                                            \
        snprintf(what, sizeof(what), "%s: %s", flip ? "flipped" : "upright", text); \
        REND(what, cond);                                                           \
    } while (0)
        draw(flip, &f, 10, 7, 'A', 0, FG, BG, 0);
        CHECK("a letter's pixels are its grey levels, column by column",
              cell_is(flip, 10, 7, G_A, FG, BG, NULL));
        draw(flip, &f, 10, 7, 'B', 0, FG, BG, 0);
        CHECK("a solid glyph is all text colour", cell_is(flip, 10, 7, G_B, FG, BG, NULL));
        draw(flip, &f, 10, 7, 'B', CELL_BOLD, FG, BG, 0);
        CHECK("bold uses the bold picture if there is one",
              cell_is(flip, 10, 7, G_B_BOLD, FG, BG, NULL));
        draw(flip, &f, 10, 7, 'A', CELL_BOLD, FG, BG, 0);
        CHECK("bold without a bold picture falls back to the regular one",
              cell_is(flip, 10, 7, G_A, FG, BG, NULL));
        draw(flip, &f, 10, 7, 'Z', 0, FG, BG, 0);
        CHECK("a character the font lacks shows the unknown-character sign",
              cell_is(flip, 10, 7, G_UNKNOWN, FG, BG, NULL));
        draw(flip, &f, 10, 7, 'Z', CELL_BOLD, FG, BG, 0);
        CHECK("also in bold", cell_is(flip, 10, 7, G_UNKNOWN, FG, BG, NULL));
        draw(flip, &f, 10, 7, 0x1f600, 0, FG, BG, 0);
        CHECK("also beyond 16 bits, which the font file can't hold",
              cell_is(flip, 10, 7, G_UNKNOWN, FG, BG, NULL));
        draw(flip, &f, 10, 7, ' ', 0, FG, BG, 0);
        CHECK("a space is only background", cell_is(flip, 10, 7, -1, FG, BG, NULL));
        draw(flip, &f, 10, 7, 0xa0, CELL_BOLD, FG, BG, 0);
        CHECK("so is a no-break space, bold too", cell_is(flip, 10, 7, -1, FG, BG, NULL));

        draw(flip, &f, 10, 7, 'A', CELL_UNDERLINE, FG, BG, 0);
        CHECK("underline: one line in the text colour, over the letter",
              cell_is(flip, 10, 7, G_A, FG, BG, p_underline));
        draw(flip, &f, 10, 7, 'A', CELL_STRIKE, FG, BG, 0);
        CHECK("strike-through: one line through the middle",
              cell_is(flip, 10, 7, G_A, FG, BG, p_strike));
        draw(flip, &f, 10, 7, 'A', CELL_STRIKE | CELL_UNDERLINE, FG, BG, 0);
        CHECK("both at once", cell_is(flip, 10, 7, G_A, FG, BG, p_both));
        draw(flip, &f, 10, 7, ' ', CELL_UNDERLINE, FG, BG, 0);
        CHECK("an underlined space is a line on the background",
              cell_is(flip, 10, 7, -1, FG, BG, p_underline));

        draw(flip, &f, 10, 7, 'A', 0, FG, BG, 1);
        CHECK("block cursor: the letter in the colours swapped",
              cell_is(flip, 10, 7, G_A, BG, FG, NULL));
        draw(flip, &f, 10, 7, ' ', 0, FG, BG, 1);
        CHECK("block cursor on a space: a block of the text colour",
              cell_is(flip, 10, 7, -1, BG, FG, NULL));
        draw(flip, &f, 10, 7, 'A', CELL_UNDERLINE, FG, BG, 1);
        CHECK("block cursor: the underline takes the swapped colour too",
              cell_is(flip, 10, 7, G_A, BG, FG, p_underline_bg));
        draw(flip, &f, 10, 7, 'A', 0, FG, BG, 2);
        CHECK("underline cursor: the bottom three rows in the text colour",
              cell_is(flip, 10, 7, G_A, FG, BG, p_cursor_line));
        draw(flip, &f, 10, 7, 'A', 0, FG, BG, 3);
        CHECK("bar cursor: two columns at the left edge",
              cell_is(flip, 10, 7, G_A, FG, BG, p_cursor_bar));
        draw(flip, &f, 10, 7, 'A', 0, FG, BG, 9);
        CHECK("an unknown cursor shape draws no cursor", cell_is(flip, 10, 7, G_A, FG, BG, NULL));

        draw(flip, &f, 0, 0, 'A', 0, FG, BG, 0);
        CHECK("a cell in the top left corner", cell_is(flip, 0, 0, G_A, FG, BG, NULL));
        draw(flip, &f, SCREEN_W - FW, SCREEN_H - FH, 'A', 0, FG, BG, 0);
        CHECK("a cell in the bottom right corner",
              cell_is(flip, SCREEN_W - FW, SCREEN_H - FH, G_A, FG, BG, NULL));
        draw(flip, &f, SCREEN_W - FW, 0, 'A', 0, FG, BG, 2);
        CHECK("a cell in the top right corner, with a cursor",
              cell_is(flip, SCREEN_W - FW, 0, G_A, FG, BG, p_cursor_line));
        int changed = 0;
        for (size_t i = 0; i < FB_N; i++)
            changed += s_fb[i] != OUTSIDE;
        CHECK("and nothing else in the frame buffer changed", changed <= FW * FH);

        clear_fb();
        render_fill(s_fb, flip, 0, 0, 3, 2, 0xabcd);
        render_fill(s_fb, flip, SCREEN_W - 2, SCREEN_H - 3, 2, 3, 0x4321);
        render_fill(s_fb, flip, 100, 100, 0, 5, 0x1111);
        render_fill(s_fb, flip, 100, 100, 5, 0, 0x1111);
        int a = 0, b = 0, other = 0;
        for (size_t i = 0; i < FB_N; i++) {
            a += s_fb[i] == 0xabcd;
            b += s_fb[i] == 0x4321;
            other += s_fb[i] != OUTSIDE && s_fb[i] != 0xabcd && s_fb[i] != 0x4321;
        }
        CHECK("a fill covers its rectangle and no more, at both corners; an empty one nothing",
              a == 6 && b == 6 && other == 0 && *glass(flip, 2, 1) == 0xabcd &&
                  *glass(flip, 3, 0) == OUTSIDE && *glass(flip, 0, 2) == OUTSIDE &&
                  *glass(flip, SCREEN_W - 2, SCREEN_H - 3) == 0x4321 &&
                  *glass(flip, SCREEN_W - 3, SCREEN_H - 1) == OUTSIDE);
    }

    // The shade table keeps recent colour pairs: many pairs in turn, black on
    // black, and pairs that share a slot must not give each other's colours.
    bool ok = true;
    for (int round = 0; round < 2; round++)
        for (uint32_t k = 0; k < 100; k++) {
            const uint16_t fg = k * 2654435761u >> 7, bg = k % 7 ? (uint16_t)(k * 40503u) : 0;
            draw(false, &f, 10, 7, 'A', 0, fg, bg, 0);
            ok &= cell_is(false, 10, 7, G_A, fg, bg, NULL);
        }
    draw(false, &f, 10, 7, 'A', 0, 0, 0, 0);
    ok &= cell_is(false, 10, 7, G_A, 0, 0, NULL);
    REND("many colour pairs in turn, black on black among them, all come out right", ok);
}

/* ---- The terminal's paths a real server or user takes less often (term.c) ----- */
#define TERM(what, cond)                    \
    do {                                    \
        if (!(cond)) {                      \
            printf("FAIL term %s\n", what); \
            exit(1);                        \
        }                                   \
        printf("ok   term %s\n", what);     \
    } while (0)

static void term_unit(void)
{
    int rows, cols;
    term_get_size(&rows, &cols);
    static cell_t cells[TERM_MAX_ROWS * TERM_MAX_COLS];
    term_cursor_t cur;

    // Keys that are not plain ASCII
    key_event_t k = {.code = KEY_CHAR, .cp = 0xe9};
    term_discard_output();
    term_key(&k);
    EXPECT("a letter with an accent goes out as two UTF-8 bytes", "\xc3\xa9");
    k.cp = 0x20ac;
    term_key(&k);
    EXPECT("the euro sign as three", "\xe2\x82\xac");
    k.cp = 0x1f600;
    term_key(&k);
    EXPECT("an emoji as four", "\xf0\x9f\x98\x80");
    k = (key_event_t){.code = KEY_BACKSPACE};
    term_key(&k);
    EXPECT("Backspace is DEL", "\x7f");
    k.mods = MOD_CTRL;
    term_key(&k);
    EXPECT("Ctrl+Backspace is BS", "\x08");
    k.mods = MOD_ALT;
    term_key(&k);
    EXPECT("Alt+Backspace is ESC DEL (delete a word)", "\x1b\x7f");
    k = (key_event_t){.code = KEY_ESC};
    term_key(&k);
    EXPECT("Esc", "\x1b");

    // Dim text is halfway between its colour and the background
    TW("\x1b[2J\x1b[H\x1b[38;2;200;100;50mA\x1b[2;38;2;200;100;50mB\x1b[0m");
    term_snapshot(cells, &cur);
    const cell_t plain = cells[0], dim = cells[1];
    TERM("snapshot: the characters", plain.cp == 'A' && dim.cp == 'B' && cells[2].cp == ' ');
    TERM("dim keeps the background and leaves the colour not dimmed alone",
         dim.bg == plain.bg && dim.fg != plain.fg);
    bool half = true;
    const int shifts[] = {0, 5, 11}, widths[] = {31, 63, 31}; // blue, green, red of RGB565
    for (int i = 0; i < 3; i++) {
        const int p = plain.fg >> shifts[i] & widths[i], bg = plain.bg >> shifts[i] & widths[i],
                  d = dim.fg >> shifts[i] & widths[i];
        half &= d >= (p + bg) / 2 - 1 && d <= (p + bg) / 2 + 1;
    }
    TERM("dim text is halfway between the colour and the background, in each channel", half);
    TERM("the cursor is after the text",
         cur.visible && cur.row == 0 && cur.col == 2 && cur.shape == 1);
    TW("\x1b[?25l\x1b[5 q");
    term_snapshot(cells, &cur);
    TERM("a hidden cursor and its shape (ESC [ 5 q: a bar) are passed on",
         !cur.visible && cur.shape == 3);
    TW("\x1b[?25h\x1b[0 q");

    // History: a hundred lines through a screen of 24
    TW("\x1b[2J\x1b[H");
    for (int i = 0; i < 100; i++) {
        char l[16];
        int n = snprintf(l, sizeof(l), "line %d\r\n", i);
        term_write(l, n);
    }
    TERM("nothing scrolled back at first", term_scroll_offset() == 0 && !term_app_mode());
    uint32_t gen = term_generation();
    term_scroll(10);
    TERM("scrolling back moves the view and is noticed by the drawing task",
         term_scroll_offset() == 10 && term_generation() != gen);
    gen = term_generation();
    term_scroll(0);
    TERM("scrolling by nothing changes nothing",
         term_scroll_offset() == 10 && term_generation() == gen);
    term_snapshot(cells, &cur);
    // 100 lines on a screen of 24: lines 0..76 are in the history, the screen has 77..99 and the empty line
    TERM("scrolled back 10: the top row is history, 10 lines older than the screen's",
         !strncmp(screen_text(), "line 67\nline 68\n", 16) && cells[0].cp == 'l' &&
             cells[5].cp == '6' && cells[6].cp == '7' && cur.row == 10 + 23);
    TERM("the cursor is below the screen when it has been scrolled out of sight", !cur.visible);
    term_scroll(-3);
    TERM("scrolling forward again", term_scroll_offset() == 7);
    term_scroll(-1000);
    TERM("not past the live screen", term_scroll_offset() == 0);
    term_scroll(100000);
    TERM("nor past the oldest line", term_scroll_offset() == 77);
    term_snapshot(cells, &cur);
    TERM("the oldest line is the first one", !strncmp(screen_text(), "line 0\nline 1\n", 14));
    TERM("a short history line is padded with blanks",
         cells[6].cp == ' ' && cells[79].cp == ' ' && cells[79].bg == cells[6].bg);
    TW("more\r\n");
    TERM("new output while reading back keeps the view still",
         term_scroll_offset() == 78 && !strncmp(screen_text(), "line 0\nline 1\n", 14));
    TW("\x1b[3J");
    TERM("ESC [ 3 J (clear) throws the history away and returns to the live screen",
         term_scroll_offset() == 0);
    term_scroll(5);
    TERM("and there is nothing to scroll back to", term_scroll_offset() == 0);
    TW("x\r\n");
    term_key(&(key_event_t){.code = KEY_CHAR, .cp = 'q'});
    term_discard_output();

    // A full-screen program has no history; typing returns to the live screen
    TW("\x1b[2J\x1b[H");
    for (int i = 0; i < 40; i++)
        TW("scroll me\r\n");
    term_scroll(5);
    TERM("scrolled back on the main screen", term_scroll_offset() == 5);
    term_key(&(key_event_t){.code = KEY_CHAR, .cp = 'q'});
    term_discard_output();
    TERM("a key press jumps back to the live screen", term_scroll_offset() == 0);
    term_scroll(5);
    TW("\x1b[?1049h");
    TERM("the alternate screen is a full-screen program",
         term_app_mode() && term_scroll_offset() == 0);
    term_scroll(5);
    TERM("which can't be scrolled back", term_scroll_offset() == 0);
    TW("\x1b[?1049l");
    TERM("and the main screen is back", !term_app_mode());
    term_scroll(5);
    TERM("with its history", term_scroll_offset() == 5);
    term_scroll(-5);

    // Scrolling a full-screen program that reads the mouse (tmux with `set -g
    // mouse on`, vim with mouse=a) turns the mouse wheel instead: button 4 is
    // up (back), 5 down, at the given cell or else at the cursor.
    char big[1024];
    term_discard_output();
    TW("\x1b[?1049h\x1b[5;7H");
    term_scroll(3);
    term_scroll_at(-2, 1, 1);
    TERM("without mouse reports a full-screen program gets nothing",
         term_read_output(big, sizeof(big)) == 0 && term_scroll_offset() == 0);
    TW("\x1b[?1000h");
    term_scroll(1);
    EXPECT("with them, a wheel turn up at the cursor (row 5, column 7)", "\x1b[M`'%");
    TW("\x1b[?1006h");
    term_scroll_at(2, 3, 10);
    EXPECT("in SGR form (1006) once asked for: one turn per line, at the touched cell",
           "\x1b[<64;11;4M\x1b[<64;11;4M");
    term_scroll_at(-1, 3, 10);
    EXPECT("down is button 5", "\x1b[<65;11;4M");
    term_scroll_at(-1, 999, 999);
    EXPECT("a cell beyond the screen is its last one", "\x1b[<65;80;24M");
    term_scroll(0);
    EXPECT("scrolling by nothing sends nothing", "");
    TW("\x1b[?1003h");
    term_scroll_at(1, 0, 0);
    EXPECT("a program that follows every move hears of the pointer's first",
           "\x1b[<35;1;1M\x1b[<64;1;1M");
    term_scroll(10000);
    size_t n = term_read_output(big, sizeof(big));
    TERM("at most a screenful of turns at once (24 rows)",
         n == 24 * 10 + 10 && term_scroll_offset() == 0);
    TW("\x1b[?1049l");
    term_scroll(5);
    TERM("on the main screen the history scrolls, also with mouse reports on",
         term_scroll_offset() == 5 && term_read_output(big, sizeof(big)) == 0);
    term_scroll(-5);
    TW("\x1b[?1049h\x1b[?1003l\x1b[?1006l");
    term_scroll(2);
    TERM("and once mouse reports are off again, nothing is sent",
         term_read_output(big, sizeof(big)) == 0);
    TW("\x1b[?1000h");
    term_reset();
    term_scroll(2);
    TERM("nor after term_reset() (the session ended): the history scrolls again",
         term_read_output(big, sizeof(big)) == 0 && term_scroll_offset() == 2);
    term_scroll(-2);

    // Text dumps: what a character that doesn't fit in three bytes shows as
    TW("\x1b[2J\x1b[H\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80 ok");
    const char *shown = screen_text();
    TERM("a dump gives 2 and 3 byte characters as UTF-8 and a 4 byte one as ?",
         !strncmp(shown, "\xc3\xa9\xe2\x82\xac?  ok", 10));
}

// All the unit tests; each prints "ok ..." and the first failure ends the
// program with "FAIL ...". The key checks compare what the terminal would send
// to the server (EXPECT) with the bytes a PC terminal sends for the same keys.
/* ---- Keys that work the Tab5, not the terminal (keymap.c) --------------------- */
// The key a press at (r, c) gives, with what is held now; KEY_NONE: none.
static key_event_t key_at(int r, int c, uint32_t t)
{
    key_event_t e = {.code = KEY_NONE};
    if (!keymap_event(r, c, true, t, &e)) e = (key_event_t){.code = KEY_NONE};
    rel(r, c, t + 20);
    return e;
}
#define KEY_IS(what, e, want_code, want_mods)                                              \
    do {                                                                                   \
        const key_event_t k_ = (e);                                                        \
        if (k_.code != (want_code) || k_.mods != (want_mods)) {                            \
            printf("FAIL keymap %s: code %d mods %d, not %d %d\n", what, k_.code, k_.mods, \
                   want_code, want_mods);                                                  \
            exit(1);                                                                       \
        }                                                                                  \
        printf("ok   keymap %s\n", what);                                                  \
    } while (0)
enum {
    CTRL_R = 4,
    CTRL_C = 0,
    ALT_R = 4,
    ALT_C = 1,
    SYM_R = 3,
    SYM_C = 0,
    SHIFT_R = 3,
    SHIFT_C = 1
};

static void keymap_unit(void)
{
    keymap_release_all();
    uint32_t t = 100000;
    press(CTRL_R, CTRL_C, t);
    press(ALT_R, ALT_C, t);
    KEY_IS("Ctrl+Alt+Del: end the session", key_at(0, 13, t += 100), KEY_DISCONNECT, 0);
    KEY_IS("Ctrl+Alt+Up: brighter", key_at(3, 11, t += 100), KEY_BRIGHTER, 0);
    KEY_IS("Ctrl+Alt+Down: dimmer", key_at(4, 11, t += 100), KEY_DIMMER, 0);
    KEY_IS("Ctrl+Alt+minus: smaller font", key_at(0, 11, t += 100), KEY_FONT_SMALLER, 0);
    KEY_IS("Ctrl+Alt+Left: just that", key_at(4, 10, t += 100), KEY_LEFT, MOD_CTRL | MOD_ALT);
    rel(ALT_R, ALT_C, t += 100);
    KEY_IS("Ctrl+Del is Del for the session", key_at(0, 13, t += 100), KEY_DEL, MOD_CTRL);
    KEY_IS("Ctrl+Up is Up for the session", key_at(3, 11, t += 100), KEY_UP, MOD_CTRL);
    const key_event_t minus = key_at(0, 11, t += 100);
    KEY_IS("Ctrl+minus is a minus for the session", minus, KEY_CHAR, MOD_CTRL);
    assert(minus.cp == '-');
    rel(CTRL_R, CTRL_C, t += 100);
    assert(keymap_mods() == 0);

    press(SYM_R, SYM_C, t += 100);
    KEY_IS("Sym+Up: PgUp", key_at(3, 11, t += 100), KEY_PGUP, 0);
    press(SHIFT_R, SHIFT_C, t += 100);
    KEY_IS("Sym+Shift+Up: scroll the history up", key_at(3, 11, t += 100), KEY_SCROLL_UP, 0);
    KEY_IS("Sym+Shift+Down: scroll it down", key_at(4, 11, t += 100), KEY_SCROLL_DOWN, 0);
    rel(SYM_R, SYM_C, t += 100);
    KEY_IS("Shift+Up without Sym: Shift+Up for the session", key_at(3, 11, t += 100), KEY_UP,
           MOD_SHIFT);
    rel(SHIFT_R, SHIFT_C, t += 100);
    assert(!keymap_sym() && keymap_shift() == SHIFT_OFF);
    printf("ok   keymap no modifier left over\n");

    // Aa: held long and let go without a key is no tap
    press(SHIFT_R, SHIFT_C, t += 1000);
    assert(keymap_shift() == SHIFT_HELD);
    rel(SHIFT_R, SHIFT_C, t += 500);
    assert(keymap_shift() == SHIFT_OFF);
    key_event_t e = key_at(2, 1, t += 100);
    assert(e.code == KEY_CHAR && e.cp == 'q');
    printf("ok   keymap Aa held long, nothing typed: no capital next\n");
    // Two taps too far apart: the second takes the first back
    press(SHIFT_R, SHIFT_C, t += 1000);
    rel(SHIFT_R, SHIFT_C, t += 50);
    assert(keymap_shift() == SHIFT_ONCE);
    press(SHIFT_R, SHIFT_C, t += 500);
    rel(SHIFT_R, SHIFT_C, t += 50);
    assert(keymap_shift() == SHIFT_OFF);
    e = key_at(2, 1, t += 100);
    assert(e.cp == 'q');
    printf("ok   keymap Aa tapped twice slowly: off again\n");
    press(SHIFT_R, SHIFT_C, t += 1000);
    rel(SHIFT_R, SHIFT_C, t += 50);
    press(SHIFT_R, SHIFT_C, t += 100);
    rel(SHIFT_R, SHIFT_C, t += 50);
    assert(keymap_shift() == SHIFT_LOCK);
    press(SHIFT_R, SHIFT_C, t += 1000);
    rel(SHIFT_R, SHIFT_C, t += 50);
    assert(keymap_shift() == SHIFT_OFF);
    printf("ok   keymap Aa: caps lock shows, and a tap ends it\n");

    // Positions the keyboard can't send are nothing
    const int bad[][2] = {{-1, 0}, {KB_ROWS, 0}, {0, -1}, {0, KB_COLS}, {INT32_MIN, INT32_MAX}};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        e = (key_event_t){.code = KEY_TAB};
        assert(!keymap_event(bad[i][0], bad[i][1], true, t, &e) && e.code == KEY_TAB);
        assert(!keymap_event(bad[i][0], bad[i][1], false, t, &e) && e.code == KEY_TAB);
    }
    printf("ok   keymap positions off the keyboard: nothing\n");

    // Repeat: the last key pressed repeats; letting go of another doesn't stop it,
    // and a modifier does
    press(2, 1, t += 1000);
    press(2, 2, t += 10);
    rel(2, 1, t += 10);
    assert(keymap_repeat(t += 400, &e) && e.cp == 'w');
    rel(2, 2, t += 10);
    assert(!keymap_repeat(t += 400, &e));
    press(2, 1, t += 10);
    press(CTRL_R, CTRL_C, t += 10);
    assert(!keymap_repeat(t += 400, &e));
    rel(CTRL_R, CTRL_C, t += 10);
    rel(2, 1, t += 10);
    printf("ok   keymap repeat: the last key, until it or a modifier is let go\n");
    term_discard_output();
    keymap_release_all();
}

/* ---- Push-to-talk (talk.c, and keymap_talk_held()) ----------------------------- */
#define TALK(what, cond)                    \
    do {                                    \
        if (!(cond)) {                      \
            printf("FAIL talk %s\n", what); \
            exit(1);                        \
        }                                   \
        printf("ok   talk %s\n", what);     \
    } while (0)
static void talk_unit(void)
{
    const key_event_t ctrl_space = {.code = KEY_CHAR, .cp = ' ', .mods = MOD_CTRL};
    const key_event_t space = {.code = KEY_CHAR, .cp = ' '};
    // The press: the moment Ctrl and the space bar are both down, once
    bool was = false;
    TALK("not while nothing is held", !talk_pressed(&was, false));
    TALK("held: the press", talk_pressed(&was, true));
    TALK("still held: not again", !talk_pressed(&was, true) && !talk_pressed(&was, true));
    TALK("let go, then held again: a new press",
         !talk_pressed(&was, false) && talk_pressed(&was, true));
    talk_t idle = {0};
    TALK("Ctrl+Space held on the keyboard doesn't go to the session",
         talk_swallows(&idle, &ctrl_space, true));
    TALK("the same key over USB (not held there) does, as NUL",
         !talk_swallows(&idle, &ctrl_space, false));
    TALK("a plain space always does", !talk_swallows(&idle, &space, true));
    const key_event_t alt_k = {.code = KEY_CHAR, .cp = 'k', .mods = MOD_ALT},
                      alt_K = {.code = KEY_CHAR, .cp = 'K', .mods = MOD_ALT};
    const key_event_t k = {.code = KEY_CHAR, .cp = 'k'},
                      ctrl_alt_k = {.code = KEY_CHAR, .cp = 'k', .mods = MOD_CTRL | MOD_ALT};
    TALK("Alt+K (both cases) is held back: it sends ESC k",
         talk_holds_back(&alt_k) && talk_holds_back(&alt_K));
    TALK("k and Ctrl+Alt+K are not", !talk_holds_back(&k) && !talk_holds_back(&ctrl_alt_k));

    // The pace: nothing while the microphone starts, then one at once, the next
    // after TALK_FIRST_MS, then every TALK_EVERY_MS from the last one sent
    talk_t t = {0};
    TALK("nothing while not talking",
         talk_step(&t, 1000, true, true) == 0 && !talk_swallows(&t, &space, false));
    talk_begin(&t, 1000);
    TALK("its own repeats don't reach the session",
         talk_swallows(&t, &ctrl_space, false) && !talk_swallows(&t, &space, false));
    TALK("nothing while the microphone starts",
         talk_step(&t, 1100, true, false) == 0 && talk_step(&t, 1290, true, false) == 0);
    TALK("the first meta+k as its sound comes", talk_step(&t, 1300, true, true) == 1);
    TALK("not again before 400 ms",
         talk_step(&t, 1310, true, true) == 0 && talk_step(&t, 1699, true, true) == 0);
    TALK("again at 400 ms", talk_step(&t, 1700, true, true) == 1);
    TALK("then every 33 ms",
         talk_step(&t, 1732, true, true) == 0 && talk_step(&t, 1733, true, true) == 1);
    TALK("a round that comes late sends one, not a burst",
         talk_step(&t, 1900, true, true) == 1 && talk_step(&t, 1901, true, true) == 0 &&
             talk_step(&t, 1932, true, true) == 0 && talk_step(&t, 1933, true, true) == 1);
    TALK("letting go ends it",
         talk_step(&t, 2000, false, true) == -1 && !t.on && !talk_swallows(&t, &ctrl_space, false));
    TALK("and nothing more comes", talk_step(&t, 2100, false, true) == 0);

    // 30 s: it ends, and the key still held doesn't start it again until let go
    talk_begin(&t, 5000);
    talk_step(&t, 5300, true, true);
    uint32_t now = 5300;
    while (now + 10 < 5000 + TALK_MAX_MS)
        assert(talk_step(&t, now += 10, true, true) >= 0);
    TALK("a hold of 30 s ends", talk_step(&t, 5000 + TALK_MAX_MS, true, true) == -1 && !t.on);
    TALK("its repeats while still held don't go out", talk_swallows(&t, &ctrl_space, false));
    talk_step(&t, 5000 + TALK_MAX_MS + 50, false, false);
    TALK("let go, Ctrl+Space works again", !talk_swallows(&t, &ctrl_space, false));

    // The microphone stops by itself (the lock, a failure): talking ends too
    talk_begin(&t, 40000);
    talk_step(&t, 40300, true, true);
    TALK("the microphone stopped: it ends", talk_step(&t, 40350, true, false) == -1 && t.spent);
    // The clock wraps around after 49 days
    talk_begin(&t, UINT32_MAX - 100);
    TALK("across the clock's wrap", talk_step(&t, UINT32_MAX - 50, true, true) == 1 &&
                                        talk_step(&t, 300, true, true) == 0 &&
                                        talk_step(&t, 350, true, true) == 1);

    // The keyboard: held means Ctrl and the space bar down now, nothing else
    keymap_release_all();
    key_event_t e;
    TALK("not held at the start", !keymap_talk_held());
    keymap_event(4, 0, true, 100, &e);  // Ctrl
    keymap_event(4, 13, true, 110, &e); // space
    TALK("Ctrl+Space is a Ctrl+Space key, and held",
         e.code == KEY_CHAR && e.cp == ' ' && e.mods == MOD_CTRL && keymap_talk_held());
    keymap_event(4, 0, false, 200, &e);
    TALK("Ctrl let go: not held", !keymap_talk_held());
    keymap_event(4, 0, true, 210, &e);
    TALK("Ctrl again with the space still down: held", keymap_talk_held());
    keymap_event(4, 1, true, 220, &e);
    TALK("with Alt too: not held", !keymap_talk_held());
    keymap_event(4, 1, false, 230, &e);
    keymap_event(4, 13, false, 240, &e);
    TALK("the space let go: not held", !keymap_talk_held());
    keymap_event(4, 13, true, 250, &e);
    keymap_release_all();
    TALK("the keyboard taken off: not held", !keymap_talk_held());
    // Pressed together, the keyboard often reports the space first (seen on
    // the board): a plain space, then Ctrl. That counts too, and the space
    // doesn't repeat on into the session.
    TALK("the space first is a plain space", keymap_event(4, 13, true, 300, &e) &&
                                                 e.code == KEY_CHAR && e.cp == ' ' && !e.mods &&
                                                 !keymap_talk_held());
    keymap_event(4, 0, true, 305, &e);
    TALK("then Ctrl: held", keymap_talk_held());
    TALK("and the space no longer repeats", !keymap_repeat(305 + 2000, &e));
    keymap_release_all();

    // The status bar: MIC is never dropped, refused and failed are shown, and shortened last
    static const char *const MARK[] = {"", STATUS_MIC_TEXT, STATUS_MIC_REFUSED, STATUS_MIC_FAILED};
    const status_in_t full = {.left =
                                  "ssh administrator@a-very-long-saved-host-name.example.org:2222",
                              .mods = " CAPS Shift Ctrl Alt Sym",
                              .mods_short = " ⇪ ⌃ ⌥ Sym",
                              .clock = "14:05",
                              .zone = "CEST",
                              .wifi = "A very long Wi-Fi network name of 32 ch",
                              .wifi_up = true,
                              .bars = 3,
                              .battery = 9,
                              .battery_low = true,
                              .vpn = 2,
                              .locked = true,
                              .trial = true,
                              .wanted = true};
    for (int mic = 1; mic <= 3; mic++) {
        for (int cols = 30; cols <= 128; cols++) {
            status_in_t in = full;
            in.mic = mic;
            uint32_t row[128];
            char line[128 * 3 + 1];
            status_row(&in, cols, row, line);
            const bool shows = strstr(line, MARK[mic]) || (mic > 1 && strstr(line, "MIC!"));
            if (!shows) {
                printf("FAIL talk mark %d at %d columns: %s\n", mic, cols, line);
                exit(1);
            }
        }
    }
    printf("ok   talk MIC, MIC refused and MIC failed stay in the status bar from 30 to 128 "
           "columns\n");
    status_in_t calm = full;
    calm.mic = 0;
    uint32_t row[128];
    char line[128 * 3 + 1];
    status_row(&calm, 128, row, line);
    TALK("no mark when the microphone is off", !strstr(line, "MIC"));
}

static int unit(void)
{
    utf8_unit();
    target_unit();
    clock_unit();
    statusbar_unit();
    gesture_unit();
    usbkeys_unit();
    rtc_unit();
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
    keymap_release_all();
    keymap_unit();
    talk_unit();
    attention_unit();
    render_unit();
    term_unit();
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
    // forkpty() starts the program with a pseudo terminal of this size: what it
    // prints comes out of fd and goes into the terminal, and the terminal's
    // answers and the KEYS go back into fd.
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
    // The frame buffer is the portrait panel's (see render.h); a PPM picture
    // is landscape like the screen, so each pixel is read across. Colours are
    // RGB565 (5 bits red, 6 green, 5 blue in 16 bits) and widened to 8 bits.
    for (int y = 0; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++) {
            uint16_t v = fb[(PANEL_H - 1 - x) * PANEL_W + y];
            fputc((v >> 11) * 255 / 31, o); fputc((v >> 5 & 63) * 255 / 63, o); fputc((v & 31) * 255 / 31, o);
        }
    fclose(o);
    kill(pid, 9);
    return 0;
}
