/*
 * Bootloader hook: make sure timer group 0 is clocked before the app starts.
 *
 * Why: early in startup every ESP-IDF app switches off TIMG0's clock, and a
 * constructor switches it back on a little later. If the app crashes in
 * between (for example an abort() in another constructor), the panic causes a
 * "core" reset that does NOT reset the clock registers. On the next boot the
 * app's very first step - calibrating the RTC slow clock with TIMG0 - waits
 * forever, and the board looks dead until it is power-cycled.
 *
 * Turning the clock on here, in the 2nd-stage bootloader, makes the board
 * always recover. It costs a few bytes and microseconds.
 */
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32P4
#include "hal/timg_ll.h"
#endif

void bootloader_hooks_include(void)
{
}

void bootloader_after_init(void)
{
#if CONFIG_IDF_TARGET_ESP32P4
    _timg_ll_enable_bus_clock(0, true);
#endif
}
