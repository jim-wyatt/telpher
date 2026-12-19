/*
 * libFuzzer target: the clock chip's time registers
 * (components/rx8130/rx8130_decode.c). Built and run by test/fuzz.sh.
 *
 * After a power loss, or when the I2C bus misreads, the chip may hold any
 * bytes at all, and a time from them must not be used: the clock would then
 * start somewhere wrong, and refuse the network's time for it. The input is
 * the 7 registers (seconds, minutes, hours, weekday, day, month, year).
 *
 * rx8130_decode_time() is checked against a plainer reading of the same rule:
 * every one of the 13 decimal digits is 0 to 9, and the date and time exist,
 * which the PC's timegm() says by giving back the same fields.
 */
#define _GNU_SOURCE // timegm()
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "rx8130_decode.h"

// The bits of each register that hold the time (the others are flags), and
// how many digits each has: the seconds' top bit, say, is not part of it.
static const uint8_t MASK[7] = {0x7f, 0x7f, 0x3f, 0x7f, 0x3f, 0x1f, 0xff};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 7) return 0;
    uint8_t r[7];
    memcpy(r, data, 7);
    struct tm t;
    const bool ok = rx8130_decode_time(r, &t);

    bool digits = true;
    int v[7];
    for (int i = 0; i < 7; i++) {
        const uint8_t b = r[i] & MASK[i];
        // The weekday is one bit per day, not digits.
        if (i != 3) digits = digits && (b >> 4) <= 9 && (b & 15) <= 9;
        v[i] = (b >> 4) * 10 + (b & 15);
    }
    // seconds, minutes, hours, day, month, year as the chip means them: 2000 to 2099
    struct tm want = {.tm_sec = v[0],
                      .tm_min = v[1],
                      .tm_hour = v[2],
                      .tm_mday = v[4],
                      .tm_mon = v[5] - 1,
                      .tm_year = v[6] + 100};
    struct tm back = want;
    const time_t when = timegm(&back); // moves any field out of range on into the next
    const bool exists = when != (time_t)-1 && back.tm_sec == want.tm_sec &&
                        back.tm_min == want.tm_min && back.tm_hour == want.tm_hour &&
                        back.tm_mday == want.tm_mday && back.tm_mon == want.tm_mon &&
                        back.tm_year == want.tm_year;
    if (ok != (digits && exists)) __builtin_trap();
    if (!ok) return 0;
    // What was taken is what the registers say, and a year this century.
    if (t.tm_sec != want.tm_sec || t.tm_min != want.tm_min || t.tm_hour != want.tm_hour ||
        t.tm_mday != want.tm_mday || t.tm_mon != want.tm_mon || t.tm_year != want.tm_year ||
        t.tm_year < 100 || t.tm_year > 199)
        __builtin_trap();
    if (t.tm_wday < 0 || t.tm_wday > 6) __builtin_trap();
    return 0;
}
