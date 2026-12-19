/*
 * Touch on the screen -> scrolling through the history. Plain C, no ESP-IDF
 * calls, so test/host_test.c checks it on the PC.
 *
 * touch.c reads the touch panel about 50 times a second and hands each
 * reading to gesture_feed(), which says how many lines to scroll, or that the
 * finger tapped. Touch only ever scrolls: the history, or, in a full-screen
 * program that reads the mouse (tmux with `set -g mouse on`), with mouse-wheel
 * turns sent to it (term_scroll_at()). It never types, and it doesn't count as
 * somebody being there for the lock (only keys do, see keys_idle_ms() in
 * app.h), so a Tab5 in a bag doesn't stay unlocked. In docs/how-it-works.md
 * this is `main/gesture.c`.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

// One touch, from the first finger down to the last one up.
typedef struct {
    bool down;              // a finger is on the glass
    bool ignored;           // this touch counts for nothing: it began on the status bar, or a second finger came
    bool moved;             // it went further than a tap may
    int x0, y0;             // where it began (landscape pixels)
    int anchor;             // landscape y at which the last whole line was scrolled
    uint32_t t0;            // when it began, in ms
} gesture_t;

typedef struct {
    int lines;              // scroll by this many: > 0 back into the history (as term_scroll())
    bool tap;               // a short touch that didn't move: back to the live screen
} gesture_out_t;

#define GESTURE_TAP_SLOP 16   // pixels a finger may wander and still tap
#define GESTURE_TAP_MS   400  // the longest touch that is a tap

// The touch panel's coordinates are the frame buffer's: portrait, (px, py) with
// 0 <= px < 720 and 0 <= py < 1280. This gives the landscape point the user
// sees there, with the same mapping as render.c (also when flipped).
void gesture_landscape(int px, int py, bool flip, int *x, int *y);

// One reading of the panel: fingers on it now (0: none), and where the first
// one is. cell_h is the height of a character in pixels at the current font,
// so the text follows the finger at every size; the bottom cell_h pixels are
// the status bar, where a touch that begins there does nothing.
gesture_out_t gesture_feed(gesture_t *g, int fingers, int px, int py, bool flip, int cell_h, uint32_t now_ms);

// The character cell where the touch began, on a terminal of cols columns:
// where the mouse pointer goes for a full-screen program, so that tmux scrolls
// the pane under the finger. The columns are centred on the screen with less
// than one cell to spare, so this is off by one column at most.
void gesture_cell(const gesture_t *g, int cell_h, int cols, int *row, int *col);
