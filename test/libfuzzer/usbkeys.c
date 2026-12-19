/*
 * libFuzzer target: bytes typed over the USB cable (main/usbkeys.c). Built and
 * run by test/fuzz.sh. Each input byte goes to usbkeys_byte(), except 0xfe,
 * which stands for 30 quiet ms (usbkeys_quiet()); a real 0xfe means nothing
 * different from 0xff there. Whoever can reach the cable can type anything, so
 * the checks are about the decoder itself: its state stays in range, keys have
 * a code and only our modifier bits, Ctrl+T outside a sequence always asks for
 * the screen dump and is never a key, and nothing gets stuck: two plain letters
 * after any input give that letter.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "usbkeys.h"

static void sane(const usbkeys_t *s)
{
    if (s->esc < 0 || s->esc > 2 || s->num >= 1000 || s->mod >= 1000) __builtin_trap();
}

static void check_key(const key_event_t *k)
{
    if (k->code == KEY_NONE || (k->mods & ~(MOD_SHIFT | MOD_ALT | MOD_CTRL))) __builtin_trap();
    if (k->code != KEY_CHAR && k->cp) __builtin_trap();
    if (k->code == KEY_CHAR && k->cp > 0xff) __builtin_trap(); // from one byte
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    usbkeys_t s = {0};
    key_event_t k;
    for (size_t i = 0; i < size; i++) {
        k = (key_event_t){.code = KEY_NONE};
        if (data[i] == 0xfe) {
            const int was = s.esc;
            if (usbkeys_quiet(&s, &k) != (was == 1)) __builtin_trap();
            if (was == 1 && k.code != KEY_ESC) __builtin_trap();
        } else {
            const int was = s.esc;
            const usbkeys_result_t r = usbkeys_byte(&s, data[i], &k);
            if (r == USBKEYS_KEY) check_key(&k);
            if (r != USBKEYS_KEY && k.code != KEY_NONE)
                __builtin_trap(); // nothing written without a key
            if (data[i] == 0x14 && was == 0 && r != USBKEYS_DUMP) __builtin_trap();
            if (r == USBKEYS_DUMP && data[i] != 0x14) __builtin_trap();
        }
        sane(&s);
    }
    // Not stuck: of two plain letters, at least the second comes through as it is.
    int got = 0;
    for (int i = 0; i < 2; i++) {
        k = (key_event_t){.code = KEY_NONE};
        const bool key = usbkeys_byte(&s, 'a', &k) == USBKEYS_KEY;
        got += key && k.code == KEY_CHAR && k.cp == 'a' && !k.mods;
    }
    if (!got) __builtin_trap();
    return 0;
}
