/*
 * Drawing character cells straight into the frame buffer.
 *
 * The panel is 720 x 1280 (portrait), but the keyboard makes the Tab5 a
 * landscape machine. Instead of drawing a landscape picture and rotating it,
 * every glyph is written sideways: a landscape column is a run of
 * neighbouring frame-buffer pixels, which is also the fastest order.
 * Plain C, no ESP-IDF calls (test/ uses it to make PNG files).
 *
 * A frame buffer is the memory the display shows: one 16-bit RGB565 value per
 * pixel, row after row of the portrait panel. Writing a value there changes
 * that pixel on the glass (after the cache step in screen.c). screen.c owns the
 * frame buffer and decides which cells to draw; this file only draws them. The
 * fonts come from main/fonts/, made by tools/make_term_font.py. In
 * docs/how-it-works.md this is `main/render.c` and the section "Screen".
 */
#pragma once

#include "term.h"

#define PANEL_W 720
#define PANEL_H 1280
#define SCREEN_W PANEL_H   // landscape
#define SCREEN_H PANEL_W

// A font, read in place from the file built into the app (nothing is copied).
typedef struct {
    int w, h;              // cell size
    int nreg, nbold;       // how many regular and bold glyphs
    const uint8_t *cps, *glyphs; // sorted code points, then the glyph pictures
    int glyph_bytes;
} font_t;

// Fill in f from a font file in memory. False: not a font file of ours.
bool font_open(font_t *f, const uint8_t *data);

// Draw one cell with its top-left corner at landscape (x, y).
// cursor: 0 none, 1 block, 2 underline, 3 bar. flip: the picture is turned by
// 180 degrees (the `flip` command, for a Tab5 that stands the other way up).
void render_cell(uint16_t *fb, bool flip, const font_t *f, int x, int y, const cell_t *c, int cursor);
// Fill a landscape rectangle.
void render_fill(uint16_t *fb, bool flip, int x, int y, int w, int h, uint16_t color);
// Next character of a UTF-8 string that comes from outside (a Wi-Fi name, say).
// Moves *s on by at least one byte and never past the terminating NUL. A broken
// or cut-off sequence, an overlong form, a surrogate, a value above U+10FFFF
// and a control character each give U+FFFD; decoding resumes at the next byte
// that is not a continuation byte of the broken sequence.
uint32_t render_utf8(const char **s);
