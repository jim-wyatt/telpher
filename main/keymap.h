/*
 * From key positions to characters (plain C, see keymap.c).
 */
#pragma once

#include "term.h"

#define KB_ROWS 5
#define KB_COLS 14

typedef enum { SHIFT_OFF, SHIFT_ONCE, SHIFT_HELD, SHIFT_LOCK } shift_state_t;

// Feed one raw event from the keyboard. Returns true and fills `out` when
// it produces a key to act on.
bool keymap_event(int row, int col, bool pressed, uint32_t now_ms, key_event_t *out);
// Call often: returns true when a held key repeats.
bool keymap_repeat(uint32_t now_ms, key_event_t *out);
void keymap_release_all(void);           // the keyboard was unplugged
shift_state_t keymap_shift(void);
uint8_t keymap_mods(void);               // MOD_CTRL / MOD_ALT currently held
bool keymap_sym(void);
