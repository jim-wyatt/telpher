/*
 * What the battery readings mean. Plain C with no hardware calls, tested on
 * the PC (test/battery_unit.c).
 *
 * board.c reads the volts and the current from the INA226; these functions
 * turn them into the percent and the "charging" flag of the status bar.
 * Current: positive out of the battery, negative into it, as the INA226 reads
 * it on the Tab5. docs/how-it-works.md, "Battery", explains it in words.
 */
#pragma once

#include <stdbool.h>

#define BATTERY_NONE_V 5.0f // at or below this volts, no battery is fitted
// On a charger, at least this and a tapered current is "full". Not 8.4 V: this
// Tab5's charger finished at about 8.26 V as the INA226 reads it (94 % under the
// old straight line, under 20 mA going in), so a higher mark would never be met.
#define BATTERY_FULL_V  8.2f
#define BATTERY_TAPER_A 0.05f // charge current under this, near the top: the charger is done

// The percent, 0 to 100, from the volts and the current (A, negative while
// charging). usb: a charger is connected. 0 when no battery is fitted.
int battery_percent(float volts, float amps, bool usb);

// Whether to show "charging". was: what it showed a moment ago. It comes on
// at 30 mA into the battery and goes off only under 10 mA, so a trickle at the
// end of a charge doesn't make the "+" flicker.
bool battery_charging(bool was, bool usb, float amps);
