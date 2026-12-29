/*
 * Push-to-talk in a session to the voice host: when it starts and stops, and
 * when meta+k (TALK_KEY) goes to the session. Plain C, no ESP-IDF calls:
 * test/host_test.c checks it on the PC. The microphone itself is voice.c's,
 * and ssh.c sends what this says.
 *
 * Measured on the hub (docs/design-voice.md): Claude Code listens from the
 * first meta+k, and a gap of 300 ms between them counts as letting go. So
 * they come at an even pace, each from the time the last one went out: a round
 * that comes late sends one, never a burst to catch up.
 */
#include "talk.h"

bool talk_is_ctrl_space(const key_event_t *k)
{
    return k->code == KEY_CHAR && k->cp == ' ' && k->mods == MOD_CTRL;
}

bool talk_pressed(bool *was, bool held)
{
    const bool pressed = held && !*was;
    *was = held;
    return pressed;
}

bool talk_swallows(const talk_t *t, const key_event_t *k, bool held)
{
    return talk_is_ctrl_space(k) && (held || t->on || t->spent);
}

bool talk_holds_back(const key_event_t *k)
{
    return k->code == KEY_CHAR && (k->cp == 'k' || k->cp == 'K') && (k->mods & MOD_ALT) &&
           !(k->mods & MOD_CTRL);
}

void talk_begin(talk_t *t, uint32_t now)
{
    *t = (talk_t){.on = true, .began = now};
}

int talk_step(talk_t *t, uint32_t now, bool held, bool live)
{
    if (!held) t->spent = false;
    if (!t->on) return 0;
    // The casts keep this right when the millisecond clock wraps around
    if (!held || (t->live && !live) || (int32_t)(now - t->began) >= TALK_MAX_MS) {
        *t = (talk_t){.spent = held}; // still held: the key's repeats must not start it again
        return -1;
    }
    if (!live) return 0; // the microphone is still starting
    if (!t->live) {
        t->live = true;
        t->next = now + TALK_FIRST_MS;
        return 1;
    }
    if ((int32_t)(now - t->next) < 0) return 0;
    t->next = now + TALK_EVERY_MS;
    return 1;
}
