// Tests for main/battery_rule.c: the percent and the "charging" flag from the
// INA226's volts and amps. Run by test/run.sh.
#include <math.h>
#include <stdio.h>

#include "battery_rule.h"

static int s_failed;
static void check(const char *what, bool ok, int line)
{
    if (ok) return;
    printf("     line %d: %s\n", line, what);
    s_failed++;
}
#define CHECK(c) check(#c, (c), __LINE__)

static void t_discharging(void)
{
    CHECK(battery_percent(7.74f, 0, false) == 60); // at rest: the curve itself
    CHECK(battery_percent(8.40f, 0, false) == 100);
    CHECK(battery_percent(6.40f, 0, false) == 0);
    // Under load the terminals sag: the same volts mean a fuller pack.
    CHECK(battery_percent(7.74f, 1.0f, false) == 69);
    CHECK(battery_percent(7.74f, 1.0f, false) > battery_percent(7.74f, 0, false));
}

static void t_charging(void)
{
    // Constant current: the charger holds the terminals up, which the old straight line read as nearly full.
    CHECK(battery_percent(8.0f, -1.0f, true) == 67);
    CHECK(battery_percent(8.0f, -1.0f, true) < battery_percent(8.0f, 0, true));
    // Constant voltage: near the top, the current falls and the percent climbs with it.
    CHECK(battery_percent(8.4f, -0.5f, true) == 96);
    CHECK(battery_percent(8.4f, -0.2f, true) == 98);
    CHECK(battery_percent(8.4f, -0.06f, true) >= 99);
}

static void t_taper_to_full(void)
{
    CHECK(battery_percent(8.35f, -0.049f, true) == 100); // done: full, not stuck
    CHECK(battery_percent(8.30f, -0.04f, true) == 100);
    CHECK(battery_percent(8.30f, 0.0f, true) == 100);
    CHECK(battery_percent(8.26f, -0.01f, true) == 100); // what this Tab5 showed when done
    CHECK(battery_percent(8.19f, -0.01f, true) < 100);  // not high enough to be sure
    CHECK(battery_percent(8.30f, -0.05f, true) < 100);  // still taking a charge
    CHECK(battery_percent(8.30f, -0.04f, false) < 100); // no charger: that low current says nothing
}

static void t_none_and_bounds(void)
{
    CHECK(battery_percent(4.9f, 0, true) == 0); // no battery fitted
    CHECK(battery_percent(5.0f, 0, false) == 0);
    CHECK(battery_percent(NAN, 0, true) == 0);
    CHECK(battery_percent(5.5f, 0, false) == 0);
    CHECK(battery_percent(9.5f, 0, false) == 100);
    CHECK(battery_percent(6.0f, 1.0f, false) == 0); // a heavy load on a low pack
    CHECK(battery_percent(8.0f, -5.0f, true) >= 0);
    // Never goes down as the volts go up, and never leaves 0..100.
    for (float a = -2; a <= 2; a += 0.25f) {
        int last = 0;
        for (float v = 5.1f; v < 9.0f; v += 0.01f) {
            const int p = battery_percent(v, a, false);
            CHECK(p >= 0 && p <= 100 && p >= last);
            last = p;
        }
    }
}

static void t_charging_flag(void)
{
    CHECK(!battery_charging(false, true, -0.02f)); // too little to start with
    CHECK(battery_charging(false, true, -0.04f));
    CHECK(battery_charging(true, true, -0.02f)); // once on, a taper doesn't turn it off
    CHECK(battery_charging(true, true, -0.011f));
    CHECK(!battery_charging(true, true, -0.005f));
    CHECK(!battery_charging(true, true, 0.3f));
    CHECK(!battery_charging(true, false, -1.0f)); // no USB: never
    CHECK(!battery_charging(false, false, -1.0f));
}

int main(void)
{
    t_discharging();
    t_charging();
    t_taper_to_full();
    t_none_and_bounds();
    t_charging_flag();
    if (s_failed) {
        printf("battery_unit: %d failed\n", s_failed);
        return 1;
    }
    puts("ok   battery_unit");
    return 0;
}
