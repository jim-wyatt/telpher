/*
 * Is a Wi-Fi name fit to be shown? No ESP-IDF in here, so test/fuzz.sh checks
 * it on the PC against a plainer decoder.
 *
 * net.c leaves out of its list the names that aren't. A name comes from a
 * stranger's router, and the screen dump carries it to a terminal on the USB
 * cable, so it must be proper UTF-8 without control codes: no C0 codes, no DEL,
 * and no C1 codes (U+0080..U+009F), which some terminals act on like ESC [, nor
 * raw bytes or overlong forms that could stand for them. Halves of UTF-16 pairs
 * (U+D800..U+DFFF) and numbers past U+10FFFF are no characters either.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

static inline bool ssid_fits(const uint8_t *p)
{
    while (*p) {
        uint32_t c = *p++;
        int ones = 0; // the first byte's leading 1 bits: 0 (ASCII), or 2 to 4 (its length)
        while (ones < 5 && c & (0x80 >> ones))
            ones++;
        if (ones == 1 || ones == 5) return false; // a byte that can't start a character
        const int more = ones ? ones - 1 : 0;     // bytes that follow the first
        c &= 0x7f >> more;
        for (int i = 0; i < more; i++, p++) {
            if ((*p & 0xc0) != 0x80) return false; // also the end of the name
            c = c << 6 | (*p & 0x3f);
        }
        static const uint32_t least[] = {0, 0x80, 0x800, 0x10000}; // shorter forms are overlong
        if (c < least[more] || c < 0x20 || (c >= 0x7f && c <= 0x9f)) return false;
        if ((c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff) return false;
    }
    return true;
}
