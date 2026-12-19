/*
 * The terminal (see term.h for what it offers).
 *
 * libvterm (components/libvterm) does the hard part: it reads the bytes a
 * program sends, escape sequences included, and keeps a grid of cells. This
 * file adds what libvterm leaves to its user: the history of lines that
 * scrolled off the top, colours in the panel's format, encoding keys, and a
 * lock so that several tasks can use it. libvterm tells us about changes by
 * calling the cb_* functions below ("callbacks").
 *
 * Plain C with POSIX threads, no ESP-IDF: test/run.sh builds it on the PC.
 * On the Tab5, ESP-IDF maps pthread mutexes onto FreeRTOS ones.
 */
#include "term.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vterm.h"

// The s_ prefix marks variables that live as long as the program ("static").
static VTerm *s_vt;
static VTermScreen *s_scr;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static int s_rows, s_cols;
static uint32_t s_gen;
static VTermPos s_cursor;
static bool s_cursor_visible = true, s_altscreen;
static bool s_mouse; // the program asked for mouse reports (ESC [ ? 1000 h and the like)
static int s_cursor_shape = 1;

// History: a ring of lines that scrolled off the top
typedef struct { uint16_t len; cell_t *cells; } line_t;
static line_t s_hist[TERM_SCROLLBACK];
static cell_t *s_hist_cells;
// s_offset: how many lines the user has scrolled back; 0 is the live screen.
static int s_hist_next, s_hist_count, s_offset;
// The drawing task waits for the lock: term_write() pauses for it. volatile
// tells the compiler that another task changes it, so it is read every time.
static volatile bool s_snapshot_waiting;

// Bytes waiting to be sent to the program on the other side: encoded keys, and
// libvterm's answers when a program asks the terminal something (its size, say).
static char s_out[8192];
static size_t s_out_len;

// A call for attention (OSC 9 / OSC 777 or the bell, see term_attention()).
// volatile: read without the lock by the drawing and keyboard tasks.
static volatile bool s_attn;        // the mark is on
static volatile bool s_attn_asked;  // a request came that is not shown yet
static bool s_attn_ever;            // the mark has been on before, at s_attn_ms
static uint32_t s_attn_ms;
// The bell counts only when nobody typed in the last BELL_QUIET_MS: a shell
// rings it for a Tab that found nothing, vim for an Esc too many, and that is
// an answer to somebody who is there. term_key() has no clock, so it leaves
// s_typed, and term_attention() notes the time it sees it.
#define BELL_QUIET_MS 2000
static volatile bool s_bell;  // the bell rang, not looked at yet
static volatile bool s_typed; // a key went to the session, not looked at yet
static bool s_typed_ever;     // a key went, at s_typed_ms
static uint32_t s_typed_ms;

#define LOCK()   pthread_mutex_lock(&s_lock)
#define UNLOCK() pthread_mutex_unlock(&s_lock)

// Default text and background, and the 16 basic colours a program can ask for
// by number (black, red, green, ... then the bright ones). Ours are softer than
// the classic ones, for a small screen held close. Programs that use 256 or
// millions of colours get those from libvterm unchanged.
#define COLOR_FG 0xd6dde6
#define COLOR_BG 0x0b0f14
static const uint32_t PALETTE[16] = {
    0x1d2430, 0xff6b6b, 0x6fd88b, 0xf2c45a, 0x5ea8ff, 0xd08bff, 0x4fd1d9, 0xc9d1d9,
    0x5c6773, 0xff8f8f, 0x95eba9, 0xffd98a, 0x8cc4ff, 0xe2b3ff, 0x8aeaf0, 0xffffff,
};

// Keep the top 5, 6 and 5 bits of red, green and blue.
uint16_t rgb565(uint32_t c)
{
    return (c >> 8 & 0xf800) | (c >> 5 & 0x07e0) | (c >> 3 & 0x001f);
}

static uint16_t color565(VTermColor c)
{
    vterm_screen_convert_color_to_rgb(s_scr, &c);
    return rgb565(c.rgb.red << 16 | c.rgb.green << 8 | c.rgb.blue);
}

// Neighbouring cells mostly have the same colours: look them up once.
typedef struct { VTermColor in; uint16_t out; bool valid; } color_memo_t;
static uint16_t color_memo(color_memo_t *m, const VTermColor *c)
{
    if (!m->valid || memcmp(&m->in, c, sizeof(*c)) != 0) *m = (color_memo_t){*c, color565(*c), true};
    return m->out;
}

// Halfway between two RGB565 colours, for "dim" text
static uint16_t mix565(uint16_t a, uint16_t b)
{
    return ((a & 0xf7de) >> 1) + ((b & 0xf7de) >> 1);
}

// libvterm's cell -> our cell_t, which has only what render.c needs to draw it.
static void convert(const VTermScreenCell *c, cell_t *o)
{
    static color_memo_t fg, bg; // (the lock is held)
    o->cp = c->chars[0];
    if (o->cp == 0 || o->cp == (uint32_t)-1) o->cp = ' ';
    o->fg = color_memo(&fg, &c->fg);
    o->bg = color_memo(&bg, &c->bg);
    if (c->attrs.reverse) { uint16_t t = o->fg; o->fg = o->bg; o->bg = t; }
    if (c->attrs.dim) o->fg = mix565(o->fg, o->bg);
    if (c->attrs.conceal) o->cp = ' ';
    o->attr = (c->attrs.bold ? CELL_BOLD : 0) | (c->attrs.underline ? CELL_UNDERLINE : 0) |
              (c->attrs.strike ? CELL_STRIKE : 0) | (c->width == 2 ? CELL_WIDE : 0);
}

/* ---- libvterm callbacks (called with the lock held) -------------------- */
// libvterm calls these from inside vterm_input_write() etc., so the lock taken
// by our caller is already held. Most of them only bump s_gen, which tells the
// drawing task that there is something new to draw.
static int cb_damage(VTermRect r, void *u) { s_gen++; return 1; }
static int cb_moverect(VTermRect d, VTermRect s, void *u) { s_gen++; return 1; }

static int cb_movecursor(VTermPos pos, VTermPos old, int visible, void *u)
{
    s_cursor = pos;
    s_gen++;
    return 1;
}

static int cb_prop(VTermProp prop, VTermValue *val, void *u)
{
    switch (prop) {
    case VTERM_PROP_CURSORVISIBLE: s_cursor_visible = val->boolean; break;
    case VTERM_PROP_CURSORSHAPE:   s_cursor_shape = val->number; break;
    case VTERM_PROP_ALTSCREEN:     s_altscreen = val->boolean; s_offset = 0; break;
    case VTERM_PROP_MOUSE:         s_mouse = val->number != VTERM_PROP_MOUSE_NONE; break;
    default: break;
    }
    s_gen++;
    return 1; // accept every property, or libvterm forgets it
}

// A line scrolled off the top of the screen: keep it in the history ring. The
// oldest line is written over once TERM_SCROLLBACK lines are kept.
static int cb_pushline(int cols, const VTermScreenCell *cells, void *u)
{
    line_t *l = &s_hist[s_hist_next];
    l->cells = s_hist_cells + (size_t)s_hist_next * TERM_MAX_COLS;
    l->len = cols < TERM_MAX_COLS ? cols : TERM_MAX_COLS;
    for (int i = 0; i < l->len; i++) convert(&cells[i], &l->cells[i]);
    s_hist_next = (s_hist_next + 1) % TERM_SCROLLBACK;
    if (s_hist_count < TERM_SCROLLBACK) s_hist_count++;
    if (s_offset > 0 && s_offset < s_hist_count) s_offset++; // keep the view still while reading back
    return 1;
}

// The program asked to clear the history too (ESC [ 3 J, as `clear` does).
static int cb_sb_clear(void *u)
{
    s_hist_count = s_hist_next = s_offset = 0;
    s_gen++;
    return 1;
}

// An OSC ("operating system command", ESC ] number ; text ESC \) that libvterm
// doesn't know itself. It handles 0, 1 and 2 (window titles, which cb_prop
// ignores) and 52 (the clipboard, which we don't offer) before this is asked.
// Only 9 and 777 are taken, and only as a signal: the text comes from the
// server, so it is neither kept nor shown. libvterm hands the text over in
// pieces as it arrives (a sequence can be split between two reads from the
// network); only the last piece, frag.final, counts, so one sequence is one
// request, and one that is broken off never ends is none.
static int cb_osc(int command, VTermStringFragment frag, void *u)
{
    if (command != 9 && command != 777) return 0; // dropped, as before
    if (frag.final) s_attn_asked = true;
    return 1;
}

// BEL (0x07) on its own; the one that ends an OSC is part of that sequence
// and never gets here. tmux passes on the bells of all its windows, so this is
// how a program inside it can call; Claude Code can ring it when it is done.
static int cb_bell(void *u)
{
    s_bell = true;
    return 1;
}

static const VTermStateFallbacks FALLBACKS = {.osc = cb_osc};

static const VTermScreenCallbacks CALLBACKS = {
    .damage = cb_damage,
    .moverect = cb_moverect,
    .movecursor = cb_movecursor,
    .settermprop = cb_prop,
    .bell = cb_bell,
    .sb_pushline = cb_pushline,
    .sb_clear = cb_sb_clear,
};

// Everything that should go to the program on the other side ends up here.
static void cb_output(const char *s, size_t len, void *u)
{
    if (len > sizeof(s_out) - s_out_len) return; // nobody is reading: drop it
    memcpy(s_out + s_out_len, s, len);
    s_out_len += len;
}

/* ---- API --------------------------------------------------------------- */
static VTermColor vcolor(uint32_t c)
{
    VTermColor v;
    vterm_color_rgb(&v, c >> 16, c >> 8, c);
    return v;
}

bool term_init(int rows, int cols)
{
    // About 1.5 MB. ESP-IDF serves allocations this large from PSRAM, the
    // big external memory chip; the chip's own internal RAM is far smaller.
    s_hist_cells = calloc((size_t)TERM_SCROLLBACK * TERM_MAX_COLS, sizeof(cell_t));
    s_vt = vterm_new(rows, cols);
    if (!s_hist_cells || !s_vt) return false;
    s_rows = rows;
    s_cols = cols;
    vterm_set_utf8(s_vt, 1);
    vterm_output_set_callback(s_vt, cb_output, NULL);
    s_scr = vterm_obtain_screen(s_vt);
    vterm_screen_set_callbacks(s_scr, &CALLBACKS, NULL);
    vterm_screen_set_unrecognised_fallbacks(s_scr, &FALLBACKS, NULL);
    // The alternate screen is the second picture that full-screen programs
    // (vim, htop) draw on, so that what was there before comes back when they end.
    vterm_screen_enable_altscreen(s_scr, 1);
    vterm_screen_set_damage_merge(s_scr, VTERM_DAMAGE_SCROLL);
    VTermState *st = vterm_obtain_state(s_vt);
    for (int i = 0; i < 16; i++) {
        VTermColor c = vcolor(PALETTE[i]);
        vterm_state_set_palette_color(st, i, &c);
    }
    VTermColor fg = vcolor(COLOR_FG), bg = vcolor(COLOR_BG);
    vterm_screen_set_default_colors(s_scr, &fg, &bg);
    vterm_screen_reset(s_scr, 1);
    return true;
}

void term_resize(int rows, int cols)
{
    LOCK();
    s_rows = rows;
    s_cols = cols;
    s_offset = 0;
    vterm_set_size(s_vt, rows, cols);
    vterm_screen_flush_damage(s_scr);
    s_gen++;
    UNLOCK();
}

void term_get_size(int *rows, int *cols)
{
    LOCK();
    *rows = s_rows;
    *cols = s_cols;
    UNLOCK();
}

// After a session ends mid-program: leave its alternate screen, colours and
// modes behind, but keep the text that was on the main screen.
void term_reset(void)
{
    // \x18 first: the session may have ended in the middle of an escape sequence.
    // Then: main screen, screen not reversed, soft reset, cursor on, normal cursor
    // keys and keypad, no bracketed paste, no mouse reports, block cursor,
    // default colours, full-height scrolling region.
    static const char RESET[] = "\x18\x1b[?1049l\x1b[?5l\x1b[!p\x1b[?25h\x1b[?1l\x1b>\x1b[?2004l\x1b[?1000l\x1b[?1002l\x1b[?1003l"
                                "\x1b[?1006l\x1b[0 q\x1b[0m\x1b[r";
    LOCK();
    const VTermPos cur = s_cursor;
    const bool alt = s_altscreen;
    vterm_input_write(s_vt, RESET, sizeof(RESET) - 1);
    if (!alt) { // resetting the margins homes the cursor: put it back
        char back[24];
        int n = snprintf(back, sizeof(back), "\x1b[%d;%dH", cur.row + 1, cur.col + 1);
        vterm_input_write(s_vt, back, n);
    } else {
        char down[16];
        int n = snprintf(down, sizeof(down), "\x1b[%d;1H", s_rows);
        vterm_input_write(s_vt, down, n);
    }
    vterm_screen_flush_damage(s_scr);
    s_out_len = 0;
    s_cursor_shape = 1;
    s_attn = s_attn_asked = s_bell = false; // the session that asked is over
    UNLOCK();
}

// In small pieces, letting the drawing task in between: otherwise a flood of
// text keeps the lock and the screen seems to freeze.
void term_write(const char *data, size_t len)
{
    while (len > 0) {
        const size_t n = len < 1024 ? len : 1024;
        LOCK();
        vterm_input_write(s_vt, data, n);
        vterm_screen_flush_damage(s_scr);
        UNLOCK();
        data += n;
        len -= n;
        if (s_snapshot_waiting) usleep(1000);
    }
}

// A Unicode code point as UTF-8 (one to four bytes) into the output.
static void out_cp(uint32_t cp)
{
    char b[4];
    int n;
    if (cp < 0x80) { b[0] = cp; n = 1; }
    else if (cp < 0x800) { b[0] = 0xc0 | cp >> 6; b[1] = 0x80 | (cp & 0x3f); n = 2; }
    else if (cp < 0x10000) { b[0] = 0xe0 | cp >> 12; b[1] = 0x80 | (cp >> 6 & 0x3f); b[2] = 0x80 | (cp & 0x3f); n = 3; }
    else { b[0] = 0xf0 | cp >> 18; b[1] = 0x80 | (cp >> 12 & 0x3f); b[2] = 0x80 | (cp >> 6 & 0x3f); b[3] = 0x80 | (cp & 0x3f); n = 4; }
    cb_output(b, n, NULL);
}

void term_key(const key_event_t *k)
{
    // Our key codes -> libvterm's, which knows the escape sequences they send
    // (cursor keys, for instance, send something else inside vim than outside).
    static const VTermKey MAP[] = {
        [KEY_TAB] = VTERM_KEY_TAB, [KEY_BACKSPACE] = VTERM_KEY_BACKSPACE, [KEY_ESC] = VTERM_KEY_ESCAPE,
        [KEY_DEL] = VTERM_KEY_DEL, [KEY_INS] = VTERM_KEY_INS, [KEY_UP] = VTERM_KEY_UP, [KEY_DOWN] = VTERM_KEY_DOWN,
        [KEY_LEFT] = VTERM_KEY_LEFT, [KEY_RIGHT] = VTERM_KEY_RIGHT, [KEY_HOME] = VTERM_KEY_HOME,
        [KEY_END] = VTERM_KEY_END, [KEY_PGUP] = VTERM_KEY_PAGEUP, [KEY_PGDN] = VTERM_KEY_PAGEDOWN,
    };
    LOCK();
    s_offset = 0; // typing jumps back to the live screen
    s_gen++;
    s_attn = s_attn_asked = s_bell = false; // somebody is there and answering
    s_typed = true;
    if (k->code == KEY_CHAR) {
        // The classic encoding every server understands: Alt sends ESC first,
        // Ctrl clears the upper bits (Ctrl+C = 0x03). libvterm would send
        // newer "CSI u" codes for some of these, which older programs print.
        uint32_t c = k->cp;
        if (k->mods & MOD_CTRL) {
            if (c >= 'a' && c <= 'z') c -= 'a' - 1;
            else if (c >= '@' && c <= '_') c -= '@';
            else if (c == ' ' || c == '2') c = 0;
            else if (c == '/' || c == '-') c = 0x1f;
            else if (c == '?') c = 0x7f;
        }
        if (k->mods & MOD_ALT) cb_output("\x1b", 1, NULL);
        out_cp(c);
    } else if (k->code == KEY_ENTER) {
        // Alt+Enter / Shift+Enter: ESC CR, "new line without sending" in Claude Code
        if (k->mods & (MOD_ALT | MOD_SHIFT)) cb_output("\x1b", 1, NULL);
        cb_output("\r", 1, NULL);
    } else if (k->code >= KEY_F1 && k->code <= KEY_F12) {
        vterm_keyboard_key(s_vt, VTERM_KEY_FUNCTION(k->code - KEY_F1 + 1), (VTermModifier)k->mods);
    } else if (k->code == KEY_BACKSPACE) {
        if (k->mods & MOD_ALT) cb_output("\x1b", 1, NULL);
        cb_output(k->mods & MOD_CTRL ? "\x08" : "\x7f", 1, NULL);
    } else if (k->code == KEY_ESC) {
        cb_output("\x1b", 1, NULL);
    } else if (k->code < sizeof(MAP) / sizeof(MAP[0]) && MAP[k->code]) {
        vterm_keyboard_key(s_vt, MAP[k->code], (VTermModifier)k->mods);
    }
    UNLOCK();
}

// Take up to cap bytes from the front; the rest waits for the next call.
size_t term_read_output(char *buf, size_t cap)
{
    LOCK();
    size_t n = s_out_len < cap ? s_out_len : cap;
    memcpy(buf, s_out, n);
    s_out_len -= n;
    memmove(s_out, s_out + n, s_out_len);
    UNLOCK();
    return n;
}

void term_discard_output(void)
{
    LOCK();
    s_out_len = 0;
    UNLOCK();
}

// Mouse-wheel turns for a full-screen program that reads the mouse: tmux
// scrolls its own history with them, vim and less their text. libvterm writes
// them in the form the program asked for (SGR 1006 and the older ones). The
// pointer goes to the given cell first, so that tmux scrolls the pane under the
// finger; without one, to the cursor, which tmux keeps in the active pane.
static void wheel(int lines, int row, int col)
{
    if (row < 0 || col < 0) {
        row = s_cursor.row;
        col = s_cursor.col;
    }
    if (row >= s_rows) row = s_rows - 1;
    if (col >= s_cols) col = s_cols - 1;
    vterm_mouse_move(s_vt, row, col, VTERM_MOD_NONE);
    // One turn per line, at most a screenful at once: each is a dozen bytes
    // for the output buffer.
    const int n = lines < 0 ? -lines : lines;
    for (int i = 0; i < n && i < s_rows; i++)
        vterm_mouse_button(s_vt, lines > 0 ? 4 : 5, true, VTERM_MOD_NONE);
}

void term_scroll(int lines)
{
    term_scroll_at(lines, -1, -1);
}

void term_scroll_at(int lines, int row, int col)
{
    LOCK();
    // Only on the alternate screen: on the main one our history is worth more,
    // and a program that ended without switching mouse reports off (killed,
    // say) would otherwise get the turns typed at the shell prompt.
    if (s_altscreen && s_mouse) {
        if (lines) wheel(lines, row, col);
        UNLOCK();
        return;
    }
    int o = s_offset + lines;
    if (s_altscreen || o < 0) o = 0; // full-screen programs have no history
    if (o > s_hist_count) o = s_hist_count;
    if (o != s_offset) { s_offset = o; s_gen++; }
    UNLOCK();
}

// A request is shown only if the mark last went on a second ago or more, so a
// server that sends thousands can't make it (and the keyboard's light) flicker.
// Unsigned subtraction gives the right difference also when the clock wraps.
bool term_attention(uint32_t now_ms)
{
    // The usual case: nothing new, so no need to wait for the lock
    if (!s_attn_asked && !s_bell && !s_typed) return s_attn;
    LOCK();
    if (s_typed) {
        s_typed = false;
        s_typed_ever = true;
        s_typed_ms = now_ms;
    }
    if (s_bell) {
        s_bell = false;
        if (!s_typed_ever || now_ms - s_typed_ms >= BELL_QUIET_MS) s_attn_asked = true;
    }
    if (s_attn) {
        s_attn_asked = false; // already on
    } else if (s_attn_asked && (!s_attn_ever || now_ms - s_attn_ms >= 1000)) {
        s_attn = true;
        s_attn_asked = false;
        s_attn_ever = true;
        s_attn_ms = now_ms;
    }
    const bool on = s_attn;
    UNLOCK();
    return on;
}

// Read without the lock: one int, and a value that is a moment old does no harm.
int term_scroll_offset(void) { return s_offset; }
bool term_app_mode(void) { return s_altscreen; }
uint32_t term_generation(void) { return s_gen; }

// Row r as it is seen now: while scrolled back by s_offset lines, the first
// s_offset rows come from the history and the rest from libvterm's screen.
static void read_row(int r, cell_t *out)
{
    const cell_t blank = {.cp = ' ', .fg = rgb565(COLOR_FG), .bg = rgb565(COLOR_BG)};
    if (r < s_offset) { // a history line
        const line_t *l = &s_hist[(s_hist_next - s_offset + r + 2 * TERM_SCROLLBACK) % TERM_SCROLLBACK];
        for (int c = 0; c < s_cols; c++) out[c] = c < l->len ? l->cells[c] : blank;
        return;
    }
    for (int c = 0; c < s_cols; c++) {
        VTermScreenCell vc;
        VTermPos p = {.row = r - s_offset, .col = c};
        if (vterm_screen_get_cell(s_scr, p, &vc)) convert(&vc, &out[c]);
        else out[c] = blank;
    }
}

void term_snapshot(cell_t *out, term_cursor_t *cur)
{
    // Ask term_write() to let go of the lock between its pieces.
    s_snapshot_waiting = true;
    LOCK();
    s_snapshot_waiting = false;
    for (int r = 0; r < s_rows; r++) read_row(r, out + r * s_cols);
    cur->row = s_cursor.row + s_offset;
    cur->col = s_cursor.col;
    cur->visible = s_cursor_visible && cur->row < s_rows;
    cur->shape = s_cursor_shape;
    UNLOCK();
}

// The lock is let go before each put(): put() prints, and printing over USB can
// be slow. The buffers (about 2 KB) are static, not on the stack of the
// caller, keyboard.c's USB task, which has 4 KB in all.
void term_dump_text(void (*put)(const char *line, void *arg), void *arg)
{
    static cell_t row[TERM_MAX_COLS];
    static char line[TERM_MAX_COLS * 4 + 1];
    for (int r = 0;; r++) {
        LOCK();
        const bool done = r >= s_rows;
        size_t n = 0, end = 0;
        if (!done) {
            read_row(r, row);
            for (int c = 0; c < s_cols; c++) {
                uint32_t cp = row[c].cp;
                if (cp < 0x80) line[n++] = cp;
                else if (cp < 0x800) { line[n++] = 0xc0 | cp >> 6; line[n++] = 0x80 | (cp & 0x3f); }
                else if (cp < 0x10000) { line[n++] = 0xe0 | cp >> 12; line[n++] = 0x80 | (cp >> 6 & 0x3f); line[n++] = 0x80 | (cp & 0x3f); }
                else line[n++] = '?';
                if (cp != ' ') end = n;
            }
        }
        UNLOCK();
        if (done) return;
        line[end] = '\0';
        put(line, arg);
    }
}
