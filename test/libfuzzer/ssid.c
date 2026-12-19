/*
 * libFuzzer target: a Wi-Fi name from the air (main/ssid.h). Built and run by
 * test/fuzz.sh. The input is the name's bytes; a NUL ends it, as in the scan.
 *
 * ssid_fits() works out each character's number and then tests it. This checks
 * it against a plainer reading of the same rule: the table of well-formed byte
 * sequences in the Unicode standard (chapter 3, table 3-7), which says for each
 * first byte what the second may be, with the control codes taken out after.
 * The two must agree on every input.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ssid.h"

// Unicode's table 3-7: the first byte, how many bytes follow, the range of the second.
static bool well_formed(const uint8_t *p, size_t n, size_t *len)
{
    static const struct {
        uint8_t lo, hi, more, second_lo, second_hi;
    } rows[] = {
        {0x00, 0x7f, 0, 0, 0},       {0xc2, 0xdf, 1, 0x80, 0xbf}, {0xe0, 0xe0, 2, 0xa0, 0xbf},
        {0xe1, 0xec, 2, 0x80, 0xbf}, {0xed, 0xed, 2, 0x80, 0x9f}, {0xee, 0xef, 2, 0x80, 0xbf},
        {0xf0, 0xf0, 3, 0x90, 0xbf}, {0xf1, 0xf3, 3, 0x80, 0xbf}, {0xf4, 0xf4, 3, 0x80, 0x8f},
    };
    for (size_t r = 0; r < sizeof(rows) / sizeof(rows[0]); r++) {
        if (p[0] < rows[r].lo || p[0] > rows[r].hi) continue;
        const size_t more = rows[r].more;
        if (n < 1 + more) return false;
        if (more && (p[1] < rows[r].second_lo || p[1] > rows[r].second_hi)) return false;
        for (size_t i = 2; i <= more; i++)
            if (p[i] < 0x80 || p[i] > 0xbf) return false;
        *len = 1 + more;
        return true;
    }
    return false;
}

static bool fits(const uint8_t *p, size_t n)
{
    for (size_t i = 0, len; i < n; i += len) {
        if (!well_formed(p + i, n - i, &len)) return false;
        if (p[i] < 0x20 || p[i] == 0x7f) return false;      // C0 and DEL
        if (p[i] == 0xc2 && p[i + 1] <= 0x9f) return false; // C1: U+0080..U+009F
    }
    return true;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    // Exactly as long as the name and its NUL, so that reading past it is noticed.
    const uint8_t *nul = memchr(data, 0, size);
    const size_t n = nul ? (size_t)(nul - data) : size;
    uint8_t *name = malloc(n + 1);
    memcpy(name, data, n);
    name[n] = 0;
    if (ssid_fits(name) != fits(name, n)) __builtin_trap();
    free(name);
    return 0;
}
