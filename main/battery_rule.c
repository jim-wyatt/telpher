// See battery_rule.h.
#include "battery_rule.h"

#include <math.h>

// Resistance inside the pack, in ohms: the cells, the protection circuit and
// the wires between them. A guess for two cells in series (about 0.1 to
// 0.2 ohm); nobody has measured this pack. It only has to be near: it moves
// the reading by 0.1 V at the most at 0.7 A.
#define PACK_OHMS 0.15f

// The open-circuit voltage of two Li-ion cells in series (what they show with
// no current), at 0, 10, ... 100 percent. A typical curve for 4.2 V cells
// doubled, not this pack's own: it is flat in the middle, so a voltage there
// says little. The bottom is 3.2 V a cell, a little above where the board
// would be starved anyway.
static const float OCV[11] = {6.40f, 7.38f, 7.46f, 7.54f, 7.60f, 7.68f,
                              7.74f, 7.90f, 8.04f, 8.22f, 8.40f};

int battery_percent(float volts, float amps, bool usb)
{
    if (!(volts > BATTERY_NONE_V)) return 0; // also NaN
    if (usb && volts >= BATTERY_FULL_V && amps > -BATTERY_TAPER_A)
        return 100; // the charger has stopped: full, not "stuck at 94"
    // While charging the terminals sit above what the cells hold, while
    // discharging below it; amps is negative when charging, so one sum fits both.
    const float v = volts + amps * PACK_OHMS;
    if (v <= OCV[0]) return 0;
    if (v >= OCV[10]) return 100;
    int i = 0;
    while (v >= OCV[i + 1])
        i++;
    return (int)lroundf(10 * (i + (v - OCV[i]) / (OCV[i + 1] - OCV[i])));
}

bool battery_charging(bool was, bool usb, float amps)
{
    if (!usb) return false;
    return was ? amps < -0.01f : amps < -0.03f;
}
