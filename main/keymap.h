/*
 * From key positions to characters (plain C, see keymap.c).
 *
 * keyboard.c reads raw "pressed / released at row, column" events from the
 * Tab5 Keyboard and passes them in here; what comes out are key_event_t
 * (term.h) for the key queue. No ESP-IDF calls, so test/host_test.c checks it
 * on the PC. The section "Keyboard" of docs/how-it-works.md says why.
 */
#pragma once

#include "term.h"

#define KB_ROWS 5
#define KB_COLS 14

// What the Aa key is doing. ONCE: tapped, the next letter is a capital. LOCK:
// caps lock, after a double tap.
typedef enum { SHIFT_OFF, SHIFT_ONCE, SHIFT_HELD, SHIFT_LOCK } shift_state_t;

// Feed one raw event from the keyboard. Returns true and fills `out` when
// it produces a key to act on. now: a clock in milliseconds, for double
// taps and key repeat (passed in, so that tests can choose the time).
bool keymap_event(int row, int col, bool pressed, uint32_t now, key_event_t *out);
// Call often (keyboard.c: every 5 ms): returns true when a held key repeats.
bool keymap_repeat(uint32_t now, key_event_t *out);
void keymap_release_all(void);           // the keyboard was unplugged
// For the status bar (screen.c) and the keyboard's light (keyboard.c):
shift_state_t keymap_shift(void);
uint8_t keymap_mods(void);               // MOD_CTRL / MOD_ALT currently held
bool keymap_sym(void);                   // Sym is held
// Ctrl and the space bar are both down now, and nothing else of Alt or Sym:
// push-to-talk (ssh.c, docs/design-voice.md). Only this keyboard can make it
// true, never keys typed over USB, which have no releases.
bool keymap_talk_held(void);
