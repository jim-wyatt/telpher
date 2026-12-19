/*
 * The terminal: what is on the screen, and what keys send.
 *
 * A thin layer over libvterm (components/libvterm), which understands the
 * escape sequences programs like vim, htop and tmux use. Plain C without any
 * ESP-IDF calls, so test/ can run it on the PC.
 *
 * Bytes in  (from the SSH server or our own console): term_write()
 * Bytes out (encoded keys, answers to terminal queries): term_read_output()
 * Picture   (a grid of characters with colours):        term_snapshot()
 *
 * Every function may be called from any task: a mutex protects the state.
 * (A task is FreeRTOS's word for a thread: the shell, the SSH session and the
 * drawing task in screen.c each run in their own and use this at the same time.)
 *
 * Who uses it: shell.c (through con_printf) and ssh.c write into it; during a
 * session ssh.c passes keys to term_key() and sends what term_read_output()
 * gives to the server; screen.c draws term_snapshot() 60 times a second. In
 * docs/how-it-works.md this is `main/term.c`, "the terminal".
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TERM_MAX_COLS   128
#define TERM_MAX_ROWS   48
#define TERM_SCROLLBACK 1000   // lines kept above the screen
// The smallest font (screen.c) gives 1280 / 10 = 128 columns and 720 / 20 - 1 =
// 35 rows (one row is the status bar); TERM_MAX_ROWS leaves room above that.
// Memory for the history is set aside for the widest case.

// One character cell, ready to draw
#define CELL_BOLD      0x01
#define CELL_UNDERLINE 0x02
#define CELL_STRIKE    0x04
#define CELL_WIDE      0x08    // left half of a double-width character
typedef struct {
    uint32_t cp;               // Unicode code point, ' ' if empty
    uint16_t fg, bg;           // RGB565: 5 bits red, 6 green, 5 blue, the panel's own format
    uint8_t attr;
} cell_t;

typedef struct {
    int row, col;
    bool visible;
    int shape;                 // 1 block, 2 underline, 3 bar
} term_cursor_t;

// Keys that aren't characters. keymap.c (Tab5 Keyboard) and keyboard.c (USB
// serial) produce these; term_key() turns them into what a server expects.
typedef enum {
    KEY_NONE, KEY_CHAR,        // KEY_CHAR: see key_event_t.cp
    KEY_ENTER, KEY_TAB, KEY_BACKSPACE, KEY_ESC, KEY_DEL, KEY_INS,
    KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_PGUP, KEY_PGDN,
    KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12,
    // Handled by Telpher itself, never sent
    KEY_SCROLL_UP, KEY_SCROLL_DOWN, KEY_FONT_BIGGER, KEY_FONT_SMALLER, KEY_BRIGHTER, KEY_DIMMER, KEY_DISCONNECT,
} key_code_t;

// Modifier bits. The values are the ones xterm and libvterm use, so they can be
// handed on unchanged.
#define MOD_SHIFT 1
#define MOD_ALT   2
#define MOD_CTRL  4
// One key press: what keymap.c / keyboard.c put into the key queue.
typedef struct {
    uint8_t code;              // key_code_t
    uint8_t mods;              // MOD_* bits
    uint32_t cp;               // the character, for KEY_CHAR only
} key_event_t;

// Set up libvterm and the history. Call once, before any task uses the
// terminal (screen.c does). False: not enough memory.
bool term_init(int rows, int cols);
// A new size in characters (another font). The program on the other side is
// told separately, by ssh.c.
void term_resize(int rows, int cols);
void term_get_size(int *rows, int *cols);
// Clean up after a session that ended in the middle of a full-screen program;
// see term.c.
void term_reset(void);

// Feed bytes to the terminal: text and escape sequences, from a server or from
// our own console. Anything is safe here, also hostile input (test/fuzz.c).
void term_write(const char *data, size_t len);
void term_key(const key_event_t *k);                 // encode a key into the output
size_t term_read_output(char *buf, size_t cap);      // take what should be sent
void term_discard_output(void);                      // drop it: nobody is connected

// Scrolling, by key or touch. > 0: back in the history. A full-screen program
// (the alternate screen) has no history of ours; if it asked for mouse reports,
// as tmux does with `set -g mouse on`, it gets mouse-wheel turns instead, one
// per line: up for > 0. term_scroll_at() puts the mouse pointer on the cell at
// row, col first (where a touch began); term_scroll() on the cursor.
void term_scroll(int lines);
void term_scroll_at(int lines, int row, int col);
int term_scroll_offset(void);                        // 0 = live screen
bool term_app_mode(void);                            // a full-screen program is running

// "Claude needs you": a program on the server asked for attention with OSC 9
// or OSC 777 (desktop notifications in other terminals), or rang the bell
// (BEL) when nobody had typed for two seconds. Claude Code on the hub sends
// ESC ] 9 ; Claude ESC \ when it has finished or waits for an answer; inside
// tmux, which doesn't pass that on, a program can ring the bell instead. The
// text of the sequence is thrown away unread. The mark goes on at most once a
// second, however many arrive, and off at the next key that goes to the
// session (term_key) and in term_reset(). now_ms: any clock in milliseconds;
// a request that came too soon is shown once a second has passed, so the
// caller should ask now and then (screen.c does, 60 times a second). Safe from
// any task.
bool term_attention(uint32_t now_ms);

// Changes whenever the picture does. The drawing task compares it with the
// value it saw last, so it need not look at every cell 60 times a second.
uint32_t term_generation(void);
// Copies the visible grid (rows x cols cells, row after row), scrolled back if
// the user is reading the history, and where the cursor is.
void term_snapshot(cell_t *out, term_cursor_t *cur);
// Calls put() once per visible row, as UTF-8 without trailing blanks. For the
// tests, and for the screen dump over USB (Ctrl+T, keyboard.c; test/deck.py).
void term_dump_text(void (*put)(const char *line, void *arg), void *arg);
// 0xRRGGBB to RGB565.
uint16_t rgb565(uint32_t rgb);
