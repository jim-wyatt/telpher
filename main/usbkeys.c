/*
 * Bytes typed over the USB cable -> keys (see usbkeys.h). keyboard.c reads the
 * bytes and puts the keys into the key queue.
 */
#include "usbkeys.h"

usbkeys_result_t usbkeys_byte(usbkeys_t *s, uint8_t c, key_event_t *out)
{
    key_event_t k = {0};
    // Terminal programs send Enter as CR, CR LF or LF: CR LF is one Enter, not two.
    const bool lf_of_crlf = c == '\n' && s->after_cr;
    s->after_cr = c == '\r' && s->esc == 0;
    if (lf_of_crlf) return USBKEYS_NOTHING;
    if (s->esc == 1) {
        if (c == '[' || c == 'O') {
            s->esc = 2;
            s->num = s->mod = 0;
            s->second = false;
            return USBKEYS_NOTHING;
        }
        s->esc = 0;
        k = c == '\r' ? (key_event_t){.code = KEY_ENTER, .mods = MOD_ALT}
                      : (key_event_t){.code = KEY_CHAR, .cp = c, .mods = MOD_ALT};
    } else if (s->esc == 2) {
        if (c >= '0' && c <= '9') {
            uint32_t *v = s->second ? &s->mod : &s->num;
            *v = (*v * 10 + c - '0') % 1000;
            return USBKEYS_NOTHING;
        }
        if (c == ';') {
            s->second = true;
            return USBKEYS_NOTHING;
        }
        s->esc = 0;
        const uint32_t num = s->num;
        k.code = c == 'A'               ? KEY_UP
                 : c == 'B'             ? KEY_DOWN
                 : c == 'C'             ? KEY_RIGHT
                 : c == 'D'             ? KEY_LEFT
                 : c == 'H'             ? KEY_HOME
                 : c == 'F'             ? KEY_END
                 : c == '~' && num == 3 ? KEY_DEL
                 : c == '~' && num == 5 ? KEY_PGUP
                 : c == '~' && num == 6 ? KEY_PGDN
                                        : KEY_NONE;
        if (s->mod > 1)
            k.mods = (s->mod - 1) & (MOD_SHIFT | MOD_ALT | MOD_CTRL); // the same bits as ours
    } else if (c == 0x1b) {
        s->esc = 1;
        return USBKEYS_NOTHING;
    } else if (c == '\r' || c == '\n')
        k.code = KEY_ENTER;
    else if (c == '\t')
        k.code = KEY_TAB;
    else if (c == 0x7f || c == 8)
        k.code = KEY_BACKSPACE;
    else if (c == 0x14)
        return USBKEYS_DUMP;
    else if (c < 0x20)
        k = (key_event_t){.code = KEY_CHAR, .cp = c ? c + '`' : ' ', .mods = MOD_CTRL};
    else if (c < 0x7f)
        k = (key_event_t){.code = KEY_CHAR, .cp = c};
    if (c >= 0x1c && c < 0x20 && k.mods == MOD_CTRL) k.cp = c + '@'; // Ctrl+\ ] ^ _
    if (k.code == KEY_NONE) return USBKEYS_NOTHING;
    *out = k;
    return USBKEYS_KEY;
}

bool usbkeys_quiet(usbkeys_t *s, key_event_t *out)
{
    if (s->esc != 1) return false;
    s->esc = 0;
    *out = (key_event_t){.code = KEY_ESC};
    return true;
}
