/*
 * Push-to-talk in a session (plain C, see talk.c). ssh.c asks it what to do
 * each round of a session to the voice host; test/host_test.c checks it on
 * the PC. docs/design-voice.md says why it works this way.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "term.h"

#define TALK_KEY \
    "\x1b"       \
    "k"                     // meta+k: the hub binds it to Claude Code's push-to-talk
#define TALK_FIRST_MS 400   // the first repeat, as a held key's (keymap.c)
#define TALK_EVERY_MS 33    // then this often: the hub takes a gap of 300 ms for letting go
#define TALK_MAX_MS   30000 // a key stuck down doesn't stream for ever

typedef struct {
    bool on;        // talking: from the press until talk_step() says stop
    bool live;      // the sound goes out, and TALK_KEY with it
    uint32_t began; // when it was pressed
    uint32_t next;  // when TALK_KEY is due again
    bool
        spent; // it ended while still held (30 s, or the microphone stopped): not again until let go
} talk_t;

// The press: Ctrl and the space bar both down on the Tab5's own keyboard now
// (held: keymap_talk_held()), and not at the last look (*was). Either may go
// down first: pressed together, the keyboard often reports the space first,
// which then goes out as a plain space. Keys typed over USB never count.
bool talk_pressed(bool *was, bool held);
bool talk_is_ctrl_space(const key_event_t *k);
// Ctrl+Space and its repeats while it is held, while talking, or after talking
// ended with it still held: they don't go to the session. The same key from
// anywhere else (USB) does what it always did.
bool talk_swallows(const talk_t *t, const key_event_t *k, bool held);
// Alt+K typed by hand sends the bytes of TALK_KEY. In a session to the voice
// host only push-to-talk may send them, so it is held back there.
bool talk_holds_back(const key_event_t *k);
void talk_begin(talk_t *t, uint32_t now);
// Each round of a session to the voice host, also while not talking.
// held: Ctrl+Space is still down. live: the
// microphone is past its start and sending (voice_live()); it was, and isn't
// any more: stopped by the lock or a failure. Returns 1 when TALK_KEY is due
// now, 0 when nothing is, -1 when talking ends (let go, 30 s, or the
// microphone stopped).
int talk_step(talk_t *t, uint32_t now, bool held, bool live);
