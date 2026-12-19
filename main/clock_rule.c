/*
 * Which time from the network the clock may take (see clock_rule.h).
 *
 * Plain C with no ESP-IDF calls, so test/run.sh checks it on the PC. net.c
 * calls clock_judge() and clock_moved() for each answer of the time server.
 * Times are seconds since 1970 in int64_t, and the trap is overflow: the
 * network's time, the clock's and what was saved may be wildly apart or
 * damaged, so differences go through distance(), which can't overflow.
 */
#include "clock_rule.h"

#include <stdio.h>
#include <string.h>

// The distance between two times, also where a - b would not fit.
static uint64_t distance(int64_t a, int64_t b)
{
    return a > b ? (uint64_t)a - (uint64_t)b : (uint64_t)b - (uint64_t)a;
}

// From a, how far to b: positive forward. Only for distances that fit.
static int64_t step(int64_t a, int64_t b) { return b >= a ? (int64_t)distance(b, a) : -(int64_t)distance(b, a); }

// What was saved may have been damaged: never more than the rule allows.
static int64_t limit(int64_t moved) { return moved > CLOCK_STEP_MAX ? CLOCK_STEP_MAX : moved < -CLOCK_STEP_MAX ? -CLOCK_STEP_MAX : moved; }

clock_verdict_t clock_judge(int64_t net, int64_t now, bool known, int64_t floor, int64_t moved)
{
    if (net < floor) return CLOCK_TOO_EARLY;
    if (!known || now < floor) // first start, or the clock chip lost the time: near the build
        return distance(net, floor) <= CLOCK_FIRST_MAX ? CLOCK_TAKE : CLOCK_JUMP;
    if (distance(net, now) > CLOCK_STEP_MAX) return CLOCK_JUMP;
    return distance(step(now, net) + limit(moved), 0) <= CLOCK_STEP_MAX ? CLOCK_TAKE : CLOCK_JUMP;
}

int64_t clock_moved(int64_t moved, int64_t net, int64_t now, bool known)
{
    if (!known) return 0;
    // clock_judge() allows no more than a day; this only keeps the sum in range
    const int64_t by = distance(net, now) <= CLOCK_STEP_MAX ? step(now, net) : net > now ? CLOCK_STEP_MAX : -CLOCK_STEP_MAX;
    return limit(limit(moved) + by);
}

/* ---- The floor ------------------------------------------------------------ */
// Days since 1 January 1970 (H. Hinnant's days_from_civil); -1 if there is no such day.
static int64_t day_number(int y, int m, int d)
{
    static const int LENGTH[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (y < 1970 || y > 9999 || m < 1 || m > 12) return -1;
    if (d < 1 || d > LENGTH[m - 1] + (m == 2 && leap)) return -1;
    const int64_t yy = y - (m <= 2), era = yy / 400, yoe = yy - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

// n decimal digits at p as a number; -1 if one of them isn't a digit.
static int digits(const char *p, int n)
{
    int v = 0;
    for (int i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9') return -1;
        v = v * 10 + p[i] - '0';
    }
    return v;
}

// "20261218.143000" -> seconds since 1970; -1 if it isn't one.
static int64_t from_version(const char *v)
{
    if (!v || strlen(v) != 15 || v[8] != '.') return -1;
    const int64_t day = day_number(digits(v, 4), digits(v + 4, 2), digits(v + 6, 2));
    const int h = digits(v + 9, 2), m = digits(v + 11, 2), s = digits(v + 13, 2);
    if (day < 0 || h < 0 || h > 23 || m < 0 || m > 59 || s < 0 || s > 59) return -1;
    return day * 86400 + h * 3600 + m * 60 + s;
}

// "Dec 18 2026" -> seconds since 1970 at midnight UTC; -1 if it isn't one.
static int64_t from_date(const char *date)
{
    static const char MONTHS[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char name[4];
    int d, y;
    if (!date || sscanf(date, "%3s %d %d", name, &d, &y) != 3 || strlen(name) != 3) return -1;
    const char *at = strstr(MONTHS, name);
    if (!at || (at - MONTHS) % 3) return -1;
    const int64_t day = day_number(y, (int)(at - MONTHS) / 3 + 1, d);
    return day < 0 ? -1 : day * 86400;
}

int64_t clock_floor(const char *version, const char *date)
{
    // The version is a UTC time from before the build: of its commit, of when
    // tools/publish.py began it, or of when the build was configured
    // (CMakeLists.txt). __DATE__ is the build computer's local date, which can
    // be a day ahead of UTC: a day less is safe. Our builds leave the date out
    // (sdkconfig.defaults), so for them only the version counts.
    int64_t t = from_version(version);
    if (t < 0 && (t = from_date(date)) >= 0) t -= 86400;
    return t > CLOCK_FLOOR_MIN ? t : CLOCK_FLOOR_MIN;
}

/* ---- In words --------------------------------------------------------------- */
void clock_span(int64_t seconds, char *out, size_t cap)
{
    static const struct { uint64_t size; const char *name; } UNITS[] = {
        {365 * 86400ULL, "year"}, {86400, "day"}, {3600, "hour"}, {60, "minute"},
    };
    const uint64_t s = distance(seconds, 0);
    for (size_t i = 0; i < sizeof(UNITS) / sizeof(UNITS[0]); i++) {
        if (s >= 2 * UNITS[i].size) { // "2 days", but "36 hours" rather than "1 day"
            snprintf(out, cap, "%llu %ss", (unsigned long long)(s / UNITS[i].size), UNITS[i].name);
            return;
        }
    }
    snprintf(out, cap, "%llu second%s", (unsigned long long)s, s == 1 ? "" : "s");
}
