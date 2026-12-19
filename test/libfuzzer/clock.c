/*
 * libFuzzer target: which network time the clock may take (main/clock_rule.c).
 * Built and run by test/fuzz.sh. The network's time is not authenticated, so
 * every value here could come from a hostile Wi-Fi.
 *
 * The input starts with 11 bytes: the build, what was saved, and the clock
 * chip's time. Then a list of steps; each starts with a byte whose lowest
 * three bits say what it is (the higher ones choose variants):
 *   0  clock_judge() and clock_moved() with any values at all
 *   1  clock_floor() with any version and date text
 *   2  clock_span() with any number and buffer size
 *   3  the Tab5 gets a network time      \
 *   4  time passes, or the Tab5 restarts  > a Tab5 as net.c runs it
 *   5  you say yes to a time in `date`   /
 * The steps 3 to 5 check the rules of docs/how-it-works.md ("Time") over many
 * answers and restarts: the clock never goes back past the build, and without
 * your yes it stays within a day of where it would be had the network never
 * moved it.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "clock_rule.h"

#define DAY CLOCK_STEP_MAX
typedef __int128 wide; // no overflow when the checks compare any two int64_t

static const uint8_t *s_p, *s_end;
static uint64_t take(int bytes) // big-endian, zeros when the input ends
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++) v = v << 8 | (s_p < s_end ? *s_p++ : 0);
    return v;
}

static wide gap(wide a, wide b) { return a > b ? a - b : b - a; }
static wide limit(wide m) { return m > DAY ? DAY : m < -DAY ? -DAY : m; }
#define RULE(ok) \
    do { \
        if (!(ok)) { fprintf(stderr, "broken rule, line %d: %s\n", __LINE__, #ok); __builtin_trap(); } \
    } while (0)

// Step 0: the rules of clock_rule.h, for one answer.
static void judge(void)
{
    const int64_t net = take(8), now = take(8), floor = take(8), moved = take(8);
    const bool known = take(1) & 1;
    const clock_verdict_t v = clock_judge(net, now, known, floor, moved);
    RULE(v == CLOCK_TAKE || v == CLOCK_JUMP || v == CLOCK_TOO_EARLY);
    RULE((v == CLOCK_TOO_EARLY) == (net < floor)); // nothing earlier than the build, and that is the only reason
    if (v == CLOCK_TAKE && (!known || now < floor)) RULE(gap(net, floor) <= CLOCK_FIRST_MAX);
    if (v == CLOCK_TAKE && known && now >= floor) {
        RULE(gap(net, now) <= DAY);                       // a day from now at most
        RULE(gap((wide)net - now + limit(moved), 0) <= DAY); // and from where it would be, unmoved
    }
    const int64_t m = clock_moved(moved, net, now, known);
    RULE(gap(m, 0) <= DAY); // also what was saved damaged
    if (!known) RULE(m == 0);
    if (v == CLOCK_TAKE && known && now >= floor) RULE(m == limit(moved) + ((wide)net - now));
}

// Step 1: never earlier than CLOCK_FLOOR_MIN, and a version is the time it says.
static void floor_of(void)
{
    char version[40] = "", date[40] = "";
    size_t n = take(1) % sizeof(version);
    for (size_t i = 0; i < n; i++) version[i] = (char)take(1);
    n = take(1) % sizeof(date);
    for (size_t i = 0; i < n; i++) date[i] = (char)take(1);
    const int64_t f = clock_floor(version, date);
    RULE(f >= CLOCK_FLOOR_MIN);
    // The same with the C library: "YYYYMMDD.HHMMSS" in UTC
    int y, mo, d, h, mi, s, used = 0;
    if (strlen(version) == 15 && version[8] == '.' && strspn(version, "0123456789") == 8 && strspn(version + 9, "0123456789") == 6 &&
        sscanf(version, "%4d%2d%2d.%2d%2d%2d%n", &y, &mo, &d, &h, &mi, &s, &used) == 6 && used == 15) {
        struct tm tm = {.tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = h, .tm_min = mi, .tm_sec = s};
        const int64_t t = timegm(&tm);
        // timegm() moves 31 April to 1 May: such a version is no time at all
        const bool real = y >= 1970 && tm.tm_year == y - 1900 && tm.tm_mon == mo - 1 && tm.tm_mday == d &&
                          tm.tm_hour == h && tm.tm_min == mi && tm.tm_sec == s;
        if (real) RULE(f == (t > CLOCK_FLOOR_MIN ? t : CLOCK_FLOOR_MIN));
    }
}

// Step 2: the text fits, and is rounded down.
static void span(void)
{
    const int64_t seconds = take(8);
    const size_t cap = take(1) % 48;
    char *out = malloc(cap ? cap : 1); // exactly cap: writing past it is noticed
    clock_span(seconds, out, cap);
    if (cap) RULE(memchr(out, '\0', cap));
    if (cap == 47) {
        static const struct { const char *name; wide size; } UNITS[] = {
            {"year", 365 * 86400LL}, {"day", 86400}, {"hour", 3600}, {"minute", 60}, {"second", 1},
        };
        unsigned long long k = 0;
        char unit[16] = "";
        RULE(sscanf(out, "%llu %15[a-z]", &k, unit) == 2);
        const wide abs_s = gap(seconds, 0);
        for (size_t i = 0; i < sizeof(UNITS) / sizeof(UNITS[0]); i++) {
            if (strncmp(unit, UNITS[i].name, strlen(UNITS[i].name))) continue;
            RULE(k * UNITS[i].size <= abs_s && abs_s < (k + 1) * UNITS[i].size);
        }
    }
    free(out);
}

/* ---- A Tab5, as net.c uses clock_rule.c ------------------------------------ */
// Times in seconds since 1970. The clock chip runs on while the Tab5 is off.
static struct {
    int64_t clock;            // what the clock shows now
    int64_t up;               // seconds since this start (esp_timer)
    int64_t floor;            // clock_floor() of the running build
    bool trusted;             // net.c's s_trusted, s_offset, s_moved_before, s_moved
    int64_t offset, moved_before, moved;
    int64_t saved;            // the setting "clockmoved"
    bool base_known;          // where the clock would be had the network never moved it,
    int64_t base;             // since it last started from nothing or you said yes
    bool refused;             // a time was refused: `date` offers it
    int64_t refused_net, refused_up;
} t;

static void restart(bool clock_lost, int64_t first_clock)
{
    t.up = 0;
    t.trusted = false;
    t.offset = 0;
    t.moved_before = t.moved = t.saved; // net_start()
    t.refused = false;
    if (clock_lost) { // the clock chip's battery ran out: it starts from 1970 or so
        t.clock = first_clock;
        t.base_known = false;
    }
}

static void answer(int64_t net)
{
    const int64_t was = t.clock;
    if (!t.trusted && was >= t.floor) { // as sntp_sync_time() in net.c
        t.trusted = true;
        t.offset = was - t.up;
        if (!t.base_known) { // the first start this program sees: take what was saved as true
            t.base_known = true;
            t.base = was - (int64_t)limit(t.moved_before);
        }
        RULE(t.base == was - limit(t.moved_before)); // what was saved is how far the network moved it
    }
    const int64_t expect = t.up + t.offset;
    const bool known = t.trusted;
    const clock_verdict_t v = clock_judge(net, expect, known, t.floor, t.moved_before);
    if (v == CLOCK_JUMP) {
        t.refused = true;
        t.refused_net = net;
        t.refused_up = t.up;
    }
    if (v != CLOCK_TAKE) return;
    t.moved = clock_moved(t.moved_before, net, expect, known);
    if (!known) {
        t.offset = net - t.up;
        t.moved_before = 0;
        t.base_known = true;
        t.base = net; // the clock begins here
    }
    t.trusted = true;
    t.refused = false;
    t.clock = net;
    t.saved = t.moved; // save_moved(): here at once and exactly
    // The rules
    RULE(net >= t.floor);                          // never earlier than the build
    if (!known) RULE(net - (wide)t.floor <= CLOCK_FIRST_MAX); // a clock from nothing: near the build
    RULE(gap(t.clock, t.base) <= DAY);             // within a day of the unmoved clock
    RULE(t.moved == t.clock - t.base);             // and the count of how far is right
}

static void say_yes(void) // net_time_take()
{
    if (!t.refused) return;
    const int64_t now = t.refused_net + (t.up - t.refused_up);
    t.trusted = true;
    t.offset = now - t.up;
    t.moved_before = t.moved = t.saved = 0;
    t.refused = false;
    t.clock = now;
    t.base_known = true;
    t.base = now;
}

static void pass(int64_t seconds)
{
    t.up += seconds;
    t.clock += seconds;
    t.base += seconds;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    s_p = data;
    s_end = data + size;
    memset(&t, 0, sizeof(t));
    t.floor = CLOCK_FLOOR_MIN + (int64_t)take(3);   // a build from some time in the first half year of the rule
    t.saved = (int32_t)take(4);                     // NVS keeps an int: possibly damaged
    t.clock = t.floor + (int64_t)(int32_t)take(4);  // the clock chip, which may have kept a time
    restart(false, 0);
    while (s_p < s_end) {
        const uint8_t op = take(1);
        switch (op & 7) {
        case 0: judge(); break;
        case 1: floor_of(); break;
        case 2: span(); break;
        case 3: { // a network time near the clock, near the build, or anything an answer can hold
            // (SNTP has 32 bits for the seconds: 2^40 is far beyond, and leaves
            // room to add the time that passes without overflowing)
            const int64_t d = (int32_t)take(4);
            answer(op & 8 ? (int64_t)take(5) : op & 16 ? t.floor + d : t.clock + d);
            break;
        }
        case 4: { // time passes; then perhaps a restart, perhaps with a newer build, perhaps with the clock chip lost
            pass(take(3));
            if (op & 8) {
                if (op & 16) t.floor += take(3); // an update: only ever a later build
                restart(op & 32, (int64_t)(take(4) % CLOCK_FLOOR_MIN));
            }
            break;
        }
        case 5: say_yes(); break;
        default: break;
        }
    }
    return 0;
}
