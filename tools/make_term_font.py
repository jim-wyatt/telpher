#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.10"
# dependencies = ["pillow>=11", "fonttools>=4"]
# ///
"""Draw Telpher's terminal fonts (main/fonts/term*.bin).

    tools/make_term_font.py [output folder]

A terminal draws thousands of characters per second, all in same-sized cells,
so the app doesn't use TrueType at run time: this script renders every
character once, on the PC, into fixed cells with 16 grey levels.

Characters come from DejaVu Sans Mono; what it lacks comes from DejaVu Sans
(squeezed into the cell) or is drawn here: braille dots (graphs in btop),
Powerline arrows (shell prompts) and a few media symbols (Claude Code).

File format (little-endian):
    "T5FN0001"
    u16 cell_w, cell_h, regular_count, bold_count
    u16 codepoint[regular_count], codepoint[bold_count]      (both sorted)
    glyphs, regular then bold: cell_w columns of cell_h pixels, 4 bits per
    pixel, first pixel in the low nibble, each column padded to whole bytes

Glyphs are stored by COLUMN because the panel is mounted sideways: a column
of landscape pixels is a run of neighbouring pixels in the frame buffer.

How it fits: main/CMakeLists.txt builds the three .bin files into the app
(EMBED_FILES), main/render.c reads this format and draws the glyphs, and
main/screen.c picks one of the sizes. The outputs are committed, so a normal
build doesn't run this script; run it again only after changing it. It needs
the DejaVu fonts installed (Debian/Ubuntu package fonts-dejavu); `uv` fetches
pillow and fonttools by itself (the "/// script" block above).
"""
import struct
import sys
from pathlib import Path

from fontTools.ttLib import TTFont
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
DEJAVU = Path("/usr/share/fonts/truetype/dejavu")  # package fonts-dejavu
SIZES = [(10, 20), (12, 24), (16, 32)]

RANGES = [(0x21, 0x7E), (0xA1, 0x17F), (0x370, 0x3FF), (0x400, 0x45F), (0x2010, 0x2027),
          (0x2030, 0x205E), (0x2070, 0x209C), (0x20A0, 0x20BF), (0x2100, 0x214F), (0x2150, 0x218B),
          (0x2190, 0x21FF), (0x2200, 0x22FF), (0x2300, 0x23FF), (0x2500, 0x25FF), (0x2600, 0x27BF),
          (0x2800, 0x28FF), (0x2B00, 0x2B5F), (0xE0B0, 0xE0B3), (0xFFFD, 0xFFFD)]
BOLD_RANGES = [(0x21, 0x7E), (0xA1, 0x17F)]


def special(cp: int, w: int, h: int) -> Image.Image | None:
    """Characters drawn here, 4x oversampled for smooth edges."""
    s = 4
    W, H = w * s, h * s
    img = Image.new("L", (W, H), 0)
    d = ImageDraw.Draw(img)
    cx, cy = W / 2, H / 2
    if 0x2800 <= cp <= 0x28FF:  # braille: 2 x 4 dots, one bit each
        for bit, (col, row) in enumerate([(0, 0), (0, 1), (0, 2), (1, 0), (1, 1), (1, 2), (0, 3), (1, 3)]):
            if cp >> bit & 1:
                x, y, r = W * (1 + 2 * col) / 4, H * (1 + 2 * row) / 8, W * 0.13
                d.ellipse((x - r, y - r, x + r, y + r), fill=255)
    elif cp == 0xE0B0:
        d.polygon([(0, 0), (W, cy), (0, H)], fill=255)
    elif cp == 0xE0B2:
        d.polygon([(W, 0), (0, cy), (W, H)], fill=255)
    elif cp == 0xE0B1:
        d.line([(0, 0), (W, cy), (0, H)], fill=255, width=s + 2)
    elif cp == 0xE0B3:
        d.line([(W, 0), (0, cy), (W, H)], fill=255, width=s + 2)
    elif cp == 0x23FA:  # record: filled circle
        r = W * 0.40
        d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=255)
    elif cp == 0x23BF:  # bottom-left corner of a tool-result tree
        t = max(s, W // 10)
        d.rectangle((cx - t / 2, 0, cx + t / 2, cy + t / 2), fill=255)
        d.rectangle((cx - t / 2, cy - t / 2, W, cy + t / 2), fill=255)
    elif cp in (0x23F5, 0x23F4):  # play, reverse play
        r = W * 0.42
        p = [(cx - r * .8, cy - r), (cx + r, cy), (cx - r * .8, cy + r)]
        d.polygon(p if cp == 0x23F5 else [(W - x, y) for x, y in p], fill=255)
    elif cp == 0x23F8:  # pause
        r, t = W * 0.36, W * 0.24
        d.rectangle((cx - r, cy - r * 1.2, cx - r + t, cy + r * 1.2), fill=255)
        d.rectangle((cx + r - t, cy - r * 1.2, cx + r, cy + r * 1.2), fill=255)
    elif cp == 0x23F9:  # stop
        r = W * 0.36
        d.rectangle((cx - r, cy - r, cx + r, cy + r), fill=255)
    else:
        return None
    return img.resize((w, h), Image.Resampling.BOX)


def best_size(path: Path, w: int, h: int) -> tuple[ImageFont.FreeTypeFont, int]:
    """Largest size whose advance fits the cell width; baseline that centres the line."""
    px = h * 1.2
    while ImageFont.truetype(str(path), px).getlength("M") > w + 0.01:
        px -= 0.05
    font = ImageFont.truetype(str(path), px)
    asc, desc = font.getmetrics()
    return font, round((h - (asc + desc)) / 2 + asc)


def render(cp: int, w: int, h: int, mono, mono_base, mono_map, sans_path, sans_map) -> Image.Image | None:
    """One character as a w x h grey picture, or None if no font has it (it is then left out)."""
    if (img := special(cp, w, h)) is not None:
        return img
    ch = chr(cp)
    if cp in mono_map:
        if 0x2500 <= cp <= 0x259F:
            # Box drawing must touch the cell edges exactly so lines join up:
            # draw it large in its own line box, then scale that to the cell.
            f = ImageFont.truetype(mono.path, 200)
            asc, desc = f.getmetrics()
            big = Image.new("L", (round(f.getlength("M")), asc + desc), 0)
            ImageDraw.Draw(big).text((0, asc), ch, font=f, fill=255, anchor="ls")
            return big.resize((w, h), Image.Resampling.BOX)
        img = Image.new("L", (w, h), 0)
        ImageDraw.Draw(img).text((0, mono_base), ch, font=mono, fill=255, anchor="ls")
        return img
    if cp in sans_map:  # proportional font: shrink until it fits, then centre it
        px = mono.size
        while px > 4:
            f = ImageFont.truetype(str(sans_path), px)
            l, t, r, b = f.getbbox(ch, anchor="ls")
            if r - l <= w:
                break
            px -= 0.5
        img = Image.new("L", (w, h), 0)
        mid = mono_base - round(mono.size * 0.36)  # middle of the capitals
        ImageDraw.Draw(img).text(((w - (r - l)) / 2 - l, mid - (t + b) / 2), ch, font=f, fill=255, anchor="ls")
        return img
    return None


def pack(img: Image.Image) -> bytes:
    """A glyph in the file's layout: by column, two pixels per byte, 0-255 grey turned into 0-15."""
    w, h = img.size
    px = img.load()
    out = bytearray()
    for x in range(w):
        for y in range(0, h, 2):
            lo = (px[x, y] + 8) // 17
            hi = (px[x, y + 1] + 8) // 17 if y + 1 < h else 0
            out.append(lo | hi << 4)
    return bytes(out)


def main() -> None:
    out_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "main/fonts"
    out_dir.mkdir(parents=True, exist_ok=True)
    faces = [("DejaVuSansMono.ttf", "DejaVuSans.ttf", RANGES), ("DejaVuSansMono-Bold.ttf", "DejaVuSans-Bold.ttf", BOLD_RANGES)]
    cmaps = {n: set(TTFont(DEJAVU / n).getBestCmap()) for f in faces for n in f[:2]}
    for w, h in SIZES:
        cps_all, glyphs = [], b""
        for mono_name, sans_name, ranges in faces:
            mono, base = best_size(DEJAVU / mono_name, w, h)
            cps = []
            for a, b in ranges:
                for cp in range(a, b + 1):
                    img = render(cp, w, h, mono, base, cmaps[mono_name], DEJAVU / sans_name, cmaps[sans_name])
                    if img is not None:
                        cps.append(cp)
                        glyphs += pack(img)
            cps_all.append(cps)
        head = b"T5FN0001" + struct.pack("<4H", w, h, *(len(c) for c in cps_all))
        head += b"".join(struct.pack(f"<{len(c)}H", *c) for c in cps_all)
        path = out_dir / f"term{w}x{h}.bin"
        path.write_bytes(head + glyphs)
        print(f"{path.name}: {len(cps_all[0])} regular + {len(cps_all[1])} bold, {path.stat().st_size // 1024} KB")


if __name__ == "__main__":
    main()
