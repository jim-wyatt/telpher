/*
 * Bytes typed over the USB cable -> keys. Plain C, no ESP-IDF calls, so
 * test/host_test.c checks it on the PC.
 *
 * keyboard.c reads the bytes that a terminal program on the computer (such as
 * `idf.py monitor`) sends and hands each one to usbkeys_byte(). Such a program
 * sends cursor keys and the like as escape sequences (ESC [ A for Up); this
 * undoes that. An ESC on its own is the Esc key once 30 ms pass without more:
 * keyboard.c waits, and then calls usbkeys_quiet(). In docs/how-it-works.md
 * this is `main/usbkeys.c`.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "term.h"

// Where a sequence of bytes has got to. Start with all zero.
typedef struct {
    int esc;           // 1: after ESC, 2: after ESC [ or ESC O
    uint32_t num, mod; // ESC [ num ; mod letter
    bool second;       // the digits now are mod's
    bool after_cr;     // a sender of CR LF would otherwise press Enter twice
} usbkeys_t;

typedef enum {
    USBKEYS_NOTHING, // nothing yet, or nothing at all
    USBKEYS_KEY,     // a key, in *out
    USBKEYS_DUMP,    // Ctrl+T: print the screen as text
} usbkeys_result_t;

// One byte from the USB serial line.
usbkeys_result_t usbkeys_byte(usbkeys_t *s, uint8_t c, key_event_t *out);
// Nothing came for 30 ms after an ESC: true and the Esc key in *out.
bool usbkeys_quiet(usbkeys_t *s, key_event_t *out);
