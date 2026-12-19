/*
 * The RX8130's time registers -> struct tm (see rx8130_decode.h).
 */
#include "rx8130_decode.h"

#include <string.h>

// BCD: the chip stores each decimal digit in its own nibble, so 45 seconds is
// stored as 0x45 (not 0x2D).
static uint8_t bcd_to_bin(uint8_t v)
{
    return (uint8_t)((v >> 4) * 10 + (v & 0x0F));
}

static int days_in_month(int year, int month /* 1..12 */)
{
    static const uint8_t dim[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return (month == 2 && leap) ? 29 : dim[month - 1];
}

bool rx8130_decode_time(const uint8_t r[7], struct tm *utc)
{
    memset(utc, 0, sizeof(*utc));
    utc->tm_sec = bcd_to_bin(r[0] & 0x7F);
    utc->tm_min = bcd_to_bin(r[1] & 0x7F);
    utc->tm_hour = bcd_to_bin(r[2] & 0x3F); // always 24-hour mode
    utc->tm_mday = bcd_to_bin(r[4] & 0x3F);
    utc->tm_mon = bcd_to_bin(r[5] & 0x1F) - 1; // chip: 1..12, struct tm: 0..11
    utc->tm_year = bcd_to_bin(r[6]) + 100;     // chip: 00..99 = 2000..2099
    // Weekday is "one-hot": bit 0 = Sunday ... bit 6 = Saturday.
    utc->tm_wday = (r[3] & 0x7F) ? __builtin_ctz(r[3] & 0x7F) : 0;

    // A digit above 9 can still give a field in range (0x1A minutes is "20"),
    // so every digit is checked, not only the fields. The year's tens too: no
    // range check catches 0xA0 to 0xF9, which would be the years 2100 to 2159.
    int year = utc->tm_year + 1900, month = utc->tm_mon + 1;
    return utc->tm_sec < 60 && utc->tm_min < 60 && utc->tm_hour < 24 && month >= 1 && month <= 12 &&
           utc->tm_mday >= 1 && utc->tm_mday <= days_in_month(year, month) && (r[0] & 0x0F) <= 9 &&
           (r[1] & 0x0F) <= 9 && (r[2] & 0x0F) <= 9 && (r[4] & 0x0F) <= 9 && (r[5] & 0x0F) <= 9 &&
           (r[6] & 0x0F) <= 9 && r[6] >> 4 <= 9;
}
