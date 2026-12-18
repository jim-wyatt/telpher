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
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TERM_MAX_COLS   128
#define TERM_MAX_ROWS   48
#define TERM_SCROLLBACK 1000   // lines kept above the screen

// One character cell, ready to draw
#define CELL_BOLD      0x01
#define CELL_UNDERLINE 0x02
#define CELL_STRIKE    0x04
#define CELL_WIDE      0x08    // left half of a double-width character
typedef struct {
    uint32_t cp;               // Unicode code point, ' ' if empty
    uint16_t fg, bg;           // RGB565
    uint8_t attr;
} cell_t;

typedef struct {
    int row, col;
    bool visible;
    int shape;                 // 1 block, 2 underline, 3 bar
} term_cursor_t;

// Keys that aren't characters
typedef enum {
    KEY_NONE, KEY_CHAR,        // KEY_CHAR: see key_event_t.cp
    KEY_ENTER, KEY_TAB, KEY_BACKSPACE, KEY_ESC, KEY_DEL, KEY_INS,
    KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_PGUP, KEY_PGDN,
    KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12,
    // Handled by the cyberdeck itself, never sent
    KEY_SCROLL_UP, KEY_SCROLL_DOWN, KEY_FONT_BIGGER, KEY_FONT_SMALLER, KEY_BRIGHTER, KEY_DIMMER, KEY_DISCONNECT,
} key_code_t;

#define MOD_SHIFT 1
#define MOD_ALT   2
#define MOD_CTRL  4
typedef struct {
    uint8_t code;              // key_code_t
    uint8_t mods;
    uint32_t cp;
} key_event_t;

bool term_init(int rows, int cols);
void term_resize(int rows, int cols);
void term_get_size(int *rows, int *cols);
void term_reset(void);

void term_write(const char *data, size_t len);
void term_key(const key_event_t *k);                 // encode a key into the output
size_t term_read_output(char *buf, size_t cap);      // take what should be sent
void term_discard_output(void);

void term_scroll(int lines);                         // > 0: back in history
int term_scroll_offset(void);                        // 0 = live screen
bool term_app_mode(void);                            // a full-screen program is running

uint32_t term_generation(void);                      // changes whenever the picture does
// Copies the visible grid (rows x cols cells, row after row).
void term_snapshot(cell_t *out, term_cursor_t *cur);
void term_dump_text(void (*put)(const char *line, void *arg), void *arg); // for tests
uint16_t rgb565(uint32_t rgb);
