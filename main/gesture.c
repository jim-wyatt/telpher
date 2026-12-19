/*
 * Touch -> scrolling (see gesture.h for what it is for).
 *
 * A drag moves the text with the finger: down brings earlier lines into view,
 * as on a phone. It scrolls by whole lines only, one for every character
 * height the finger travels, and keeps the rest of the way for the next
 * reading, so a slow drag scrolls as far as a quick one.
 */
#include "gesture.h"

#include <stdlib.h>

#include "render.h"

// render.c's at() draws landscape (x, y) at frame-buffer row PANEL_H - 1 - x,
// column y; flipped, at row x, column PANEL_W - 1 - y. This is the way back.
void gesture_landscape(int px, int py, bool flip, int *x, int *y)
{
    // The panel is hardware too: keep what it says inside the glass.
    if (px < 0) px = 0;
    if (px >= PANEL_W) px = PANEL_W - 1;
    if (py < 0) py = 0;
    if (py >= PANEL_H) py = PANEL_H - 1;
    *x = flip ? py : PANEL_H - 1 - py;
    *y = flip ? PANEL_W - 1 - px : px;
}

gesture_out_t gesture_feed(gesture_t *g, int fingers, int px, int py, bool flip, int cell_h, uint32_t now_ms)
{
    gesture_out_t out = {0};
    if (cell_h < 1) cell_h = 1;
    if (fingers <= 0) { // lifted: was it a tap?
        out.tap = g->down && !g->ignored && !g->moved && now_ms - g->t0 <= GESTURE_TAP_MS;
        g->down = false;
        return out;
    }
    int x, y;
    gesture_landscape(px, py, flip, &x, &y);
    if (!g->down) { // a new touch
        *g = (gesture_t){.down = true, .x0 = x, .y0 = y, .anchor = y, .t0 = now_ms};
        g->ignored = y >= SCREEN_H - cell_h; // the status bar's row
    }
    if (fingers > 1) g->ignored = true; // two fingers: perhaps a pinch, never a scroll; not even once lifted to one
    if (g->ignored) return out;
    if (abs(x - g->x0) > GESTURE_TAP_SLOP || abs(y - g->y0) > GESTURE_TAP_SLOP) g->moved = true;
    out.lines = (y - g->anchor) / cell_h; // whole lines, towards zero; the rest stays for later
    g->anchor += out.lines * cell_h;
    return out;
}

void gesture_cell(const gesture_t *g, int cell_h, int cols, int *row, int *col)
{
    *row = g->y0 / (cell_h < 1 ? 1 : cell_h);
    *col = g->x0 * cols / SCREEN_W;
}
