#include "render.h"

#include <string.h>

static uint16_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }

bool font_open(font_t *f, const uint8_t *d) // format: tools/make_term_font.py
{
    if (memcmp(d, "T5FN0001", 8) != 0) return false;
    f->w = rd16(d + 8);
    f->h = rd16(d + 10);
    f->nreg = rd16(d + 12);
    f->nbold = rd16(d + 14);
    f->cps = d + 16;
    f->glyphs = f->cps + 2 * (f->nreg + f->nbold);
    f->glyph_bytes = f->w * ((f->h + 1) / 2);
    return true;
}

static int find(const uint8_t *cps, int n, uint32_t cp) // binary search, -1 if missing
{
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t v = rd16(cps + 2 * mid);
        if (v == cp) return mid;
        if (v < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

static const uint8_t *glyph(const font_t *f, uint32_t cp, bool bold)
{
    if (cp == ' ' || cp == 0xa0) return NULL;
    int i = -1;
    if (bold) {
        i = find(f->cps + 2 * f->nreg, f->nbold, cp);
        if (i >= 0) i += f->nreg;
    }
    if (i < 0) i = find(f->cps, f->nreg, cp);
    if (i < 0) i = find(f->cps, f->nreg, 0xfffd); // "unknown character"
    return i < 0 ? NULL : f->glyphs + (size_t)i * f->glyph_bytes;
}

// 16 steps from bg to fg. Text has few colour pairs, so keep the last few.
static const uint16_t *blend_table(uint16_t fg, uint16_t bg)
{
    static struct { uint32_t key; uint16_t t[16]; } cache[16];
    const uint32_t key = ((uint32_t)fg << 16 | bg) ^ 1; // ^1: an all-zero entry isn't a hit for black on black
    unsigned slot = (key * 2654435761u) >> 28;
    if (cache[slot].key != key) {
        for (int a = 0; a < 16; a++) {
            int r = ((fg >> 11) * a + (bg >> 11) * (15 - a) + 7) / 15;
            int g = ((fg >> 5 & 63) * a + (bg >> 5 & 63) * (15 - a) + 7) / 15;
            int b = ((fg & 31) * a + (bg & 31) * (15 - a) + 7) / 15;
            cache[slot].t[a] = r << 11 | g << 5 | b;
        }
        cache[slot].key = key;
    }
    return cache[slot].t;
}

// Landscape (x, y) -> frame buffer. Moving down one landscape pixel moves
// +1 in the buffer, or -1 when the picture is flipped (turned by 180 degrees).
static inline uint16_t *at(uint16_t *fb, bool flip, int x, int y)
{
    return flip ? fb + x * PANEL_W + (PANEL_W - 1 - y) : fb + (PANEL_H - 1 - x) * PANEL_W + y;
}

void render_fill(uint16_t *fb, bool flip, int x, int y, int w, int h, uint16_t color)
{
    for (int i = 0; i < w; i++) {
        uint16_t *p = at(fb, flip, x + i, flip ? y + h - 1 : y);
        for (int j = 0; j < h; j++) p[j] = color;
    }
}

void render_cell(uint16_t *fb, bool flip, const font_t *f, int x, int y, const cell_t *c, int cursor)
{
    uint16_t fg = c->fg, bg = c->bg;
    if (cursor == 1) { fg = c->bg; bg = c->fg; }
    const uint8_t *g = glyph(f, c->cp, c->attr & CELL_BOLD);
    if (!g) {
        render_fill(fb, flip, x, y, f->w, f->h, bg);
    } else {
        const uint16_t *t = blend_table(fg, bg);
        const int step = flip ? -1 : 1, stride = (f->h + 1) / 2;
        for (int gx = 0; gx < f->w; gx++, g += stride) {
            uint16_t *p = at(fb, flip, x + gx, y);
            for (int gy = 0; gy < f->h; gy++, p += step) {
                *p = t[gy & 1 ? g[gy >> 1] >> 4 : g[gy >> 1] & 15];
            }
        }
    }
    const int line = f->h / 16 + 1;
    if (c->attr & CELL_UNDERLINE) render_fill(fb, flip, x, y + f->h - line - 1, f->w, line, fg);
    if (c->attr & CELL_STRIKE) render_fill(fb, flip, x, y + f->h / 2, f->w, line, fg);
    if (cursor == 2) render_fill(fb, flip, x, y + f->h - 3, f->w, 3, c->fg);
    if (cursor == 3) render_fill(fb, flip, x, y, 2, f->h, c->fg);
}

uint32_t render_utf8(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    const unsigned b = p[0];
    int more = b >= 0xf0 && b <= 0xf4 ? 3 : b >= 0xe0 && b < 0xf0 ? 2 : b >= 0xc2 && b < 0xe0 ? 1 : 0;
    uint32_t cp = more ? b & (0x3f >> more) : b;
    int used = 1;
    for (; used <= more; used++) {
        if ((p[used] & 0xc0) != 0x80) break; // also true for the NUL: we stop there
        cp = cp << 6 | (p[used] & 63);
    }
    if (!more && b >= 0x80) cp = 0xfffd; // a lone continuation byte, C0, C1, F5..FF
    static const uint32_t least[] = {0, 0x80, 0x800, 0x10000};
    if (used <= more || cp < least[more] || cp > 0x10ffff || (cp >= 0xd800 && cp < 0xe000)) cp = 0xfffd;
    if (cp < 0x20 || (cp >= 0x7f && cp < 0xa0)) cp = 0xfffd; // not text: never draw it
    *s = (const char *)p + used;
    return cp;
}
