/*
 * The Tab5 Keyboard (70 keys, 5 rows x 14 columns) can report ready-made
 * characters, but then holding a key doesn't repeat and some Ctrl
 * combinations get lost. So we read raw key positions and do this here:
 *
 *   Aa    Shift: hold it, or tap it for one capital, or double-tap for caps lock
 *   Sym   the character printed at the top right of a key, and with other keys:
 *           Sym+1..0, -, +         F1..F12
 *           Sym+arrows             PgUp / PgDn / Home / End
 *           Sym+Aa (hold)+arrows   scroll through the history
 *           Sym+Backspace          Insert
 *   Ctrl, Alt   as on any keyboard
 *   Ctrl+Alt with + - (font size), up/down (brightness), Del (drop the SSH
 *   connection): handled by Telpher itself
 *
 * The keyboard only says which key went down or up, so all of this state lives
 * here: which modifiers are held, Shift taps, which key repeats. keyboard.c
 * feeds the events in (see keymap.h).
 */
#include "keymap.h"

#define REPEAT_DELAY_MS 400
#define REPEAT_RATE_MS  33
#define DOUBLE_TAP_MS   400

#define K(code) (0x8000 | (code))        // a key_code_t instead of a character
enum { M_SYM = 0xf001, M_SHIFT, M_CTRL, M_ALT }; // modifier keys

// What each key position gives, laid out as on the keyboard itself.
static const uint16_t BASE[KB_ROWS][KB_COLS] = {
    {K(KEY_ESC), '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '+', K(KEY_DEL)},
    {'`', '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '[', ']', '\\'},
    {K(KEY_TAB), 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', ';', '\'', K(KEY_BACKSPACE)},
    {M_SYM, M_SHIFT, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', K(KEY_UP), '_', K(KEY_ENTER)},
    {M_CTRL, M_ALT, 'z', 'x', 'c', 'v', 'b', 'n', 'm', '.', K(KEY_LEFT), K(KEY_DOWN), K(KEY_RIGHT), ' '},
};
// With Sym (0: same as without)
static const uint16_t SYM[KB_ROWS][KB_COLS] = {
    {0, K(KEY_F1), K(KEY_F2), K(KEY_F3), K(KEY_F4), K(KEY_F5), K(KEY_F6), K(KEY_F7), K(KEY_F8), K(KEY_F9), K(KEY_F10),
     K(KEY_F11), K(KEY_F12), 0},
    {'~', '?', 0, 0, 0, 0, 0, 0, '/', '<', '>', '{', '}', '|'},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, ':', '"', K(KEY_INS)},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, K(KEY_PGUP), '=', 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, ',', K(KEY_HOME), K(KEY_PGDN), K(KEY_END), 0},
};

static bool s_sym, s_shift_down, s_shift_used, s_shift_once, s_caps;
static uint8_t s_mods;
static uint32_t s_shift_press_ms, s_shift_tap_ms;
static int s_held = -1;                  // position of the repeating key
static key_event_t s_held_event;
static uint32_t s_repeat_at;
// The space bar is down. volatile: keymap_talk_held() is asked from the
// shell's task, while the keyboard's task writes it.
static volatile bool s_space_down;
static volatile uint8_t s_mods_now;

// Shift (Aa) is more than a modifier: held, it works as usual; a short tap
// makes the next letter a capital; two taps in a row turn caps lock on, and one
// more tap turns it off. s_shift_used tells a hold (other keys were pressed
// meanwhile) from a tap.
static void shift_key(bool pressed, uint32_t now)
{
    s_shift_down = pressed;
    if (pressed) {
        s_shift_used = false;
        s_shift_press_ms = now;
        return;
    }
    if (s_shift_used || now - s_shift_press_ms > DOUBLE_TAP_MS) return; // it was held, like a normal Shift
    if (s_caps) {
        s_caps = false;                  // a tap ends caps lock
    } else if (s_shift_once && now - s_shift_tap_ms < DOUBLE_TAP_MS) {
        s_caps = true;
        s_shift_once = false;
    } else {
        s_shift_once = !s_shift_once;
    }
    s_shift_tap_ms = now;
}

// The key at (row, col), with the modifiers and Shift state now in force.
static key_event_t translate(int row, int col)
{
    uint16_t v = s_sym && SYM[row][col] ? SYM[row][col] : BASE[row][col];
    key_event_t e = {.mods = s_mods};
    if (v & 0x8000) {
        e.code = v & 0xff;
        if (s_shift_down) e.mods |= MOD_SHIFT; // only a held Shift counts for Enter, Tab, arrows...
        const bool up = e.code == KEY_UP || e.code == KEY_PGUP, down = e.code == KEY_DOWN || e.code == KEY_PGDN;
        if (s_sym && s_shift_down && (up || down)) {
            e = (key_event_t){.code = up ? KEY_SCROLL_UP : KEY_SCROLL_DOWN};
        } else if (s_mods == (MOD_CTRL | MOD_ALT) && (up || down)) {
            e = (key_event_t){.code = up ? KEY_BRIGHTER : KEY_DIMMER};
        } else if (s_mods == (MOD_CTRL | MOD_ALT) && e.code == KEY_DEL) {
            e = (key_event_t){.code = KEY_DISCONNECT};
        }
        s_shift_used = true;
        return e;
    }
    if (s_mods == (MOD_CTRL | MOD_ALT) && (v == '+' || v == '-')) {
        return (key_event_t){.code = v == '+' ? KEY_FONT_BIGGER : KEY_FONT_SMALLER};
    }
    if (v >= 'a' && v <= 'z' && (s_shift_down || s_shift_once || s_caps)) v -= 'a' - 'A';
    s_shift_once = false;
    s_shift_used = true;
    e.code = KEY_CHAR;
    e.cp = v;
    return e;
}

bool keymap_event(int row, int col, bool pressed, uint32_t now, key_event_t *out)
{
    if (row < 0 || row >= KB_ROWS || col < 0 || col >= KB_COLS) return false;
    const int pos = row * KB_COLS + col;
    switch (BASE[row][col]) {
    case M_SYM:   s_sym = pressed; s_held = -1; return false;
    case M_SHIFT: shift_key(pressed, now); return false;
    case M_CTRL:
        s_mods = pressed ? s_mods | MOD_CTRL : s_mods & ~MOD_CTRL;
        s_held = -1;
        s_mods_now = s_mods;
        return false;
    case M_ALT:
        s_mods = pressed ? s_mods | MOD_ALT : s_mods & ~MOD_ALT;
        s_held = -1;
        s_mods_now = s_mods;
        return false;
    default: break;
    }
    if (BASE[row][col] == ' ') s_space_down = pressed;
    if (!pressed) {
        if (pos == s_held) s_held = -1;
        return false;
    }
    *out = translate(row, col);
    s_held = pos;
    s_held_event = *out;
    s_repeat_at = now + REPEAT_DELAY_MS;
    return true;
}

bool keymap_repeat(uint32_t now, key_event_t *out)
{
    // The cast to a signed difference keeps this right when the millisecond
    // clock wraps around (after about 49 days).
    if (s_held < 0 || (int32_t)(now - s_repeat_at) < 0) return false;
    *out = s_held_event;
    s_repeat_at = now + REPEAT_RATE_MS;
    return true;
}

void keymap_release_all(void)
{
    s_sym = s_shift_down = s_shift_once = false;
    s_mods = s_mods_now = 0;
    s_held = -1;
    s_space_down = false;
}

shift_state_t keymap_shift(void)
{
    return s_caps ? SHIFT_LOCK : s_shift_down ? SHIFT_HELD : s_shift_once ? SHIFT_ONCE : SHIFT_OFF;
}

uint8_t keymap_mods(void) { return s_mods; }
bool keymap_sym(void) { return s_sym; }
bool keymap_talk_held(void)
{
    return s_space_down && s_mods_now == MOD_CTRL && !s_sym;
}
