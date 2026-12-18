#!/usr/bin/env python3
"""Build a minimal, synthetic Quake data directory so the engine can boot to the
console without any id1 assets.  Only enough to get Draw_Init/SCR_Init up and to feed
the 2D regression harness (SCR_2DRegressionTest).

  id1/gfx/palette.lmp      768 bytes, a grey ramp (colours stay visible)
  id1/gfx/colormap.lmp     64 * 256 bytes, identity (light levels == palette index)
  id1/gfx/conback.lmp      qpic, a gradient (also used as the "pic" in the 2D test)
  id1/gfx.wad              WAD2 with "conchars" (128x128 glyph sheet)

Every glyph is a distinct, asymmetric 8x8 blob so that flips/offsets/stride bugs are
visible in a screenshot.
"""

import os
import struct
import sys

OUT = sys.argv[1] if len(sys.argv) > 1 else "id1"

PALETTE_INDEX = {}


def pal():
    p = bytearray(768)
    for i in range(256):
        # a grey ramp with the low 16 entries carrying distinct hues, so both
        # grayscale and colour output show up
        if i < 16:
            p[i * 3 + 0] = (i * 17) % 256
            p[i * 3 + 1] = (255 - i * 17) % 256
            p[i * 3 + 2] = (i * 37) % 256
        else:
            p[i * 3 + 0] = i
            p[i * 3 + 1] = i
            p[i * 3 + 2] = i
    return bytes(p)


def colormap():
    data = bytearray(64 * 256)
    for j in range(64):
        for i in range(256):
            data[j * 256 + i] = i
    return bytes(data)


def conchars():
    """128x128 8-bit glyph sheet, 16x16 cells of 8x8.

    Char c lives at cell (c & 15, c >> 4) with 1-based indices in the real Quake
    conchars; index 0 is the "transparent" cell.  Each glyph gets a border and a
    pattern that depends on the character code, so a mirrored/offset glyph is obvious.
    """
    img = bytearray(128 * 128)

    for c in range(256):
        cx = (c & 15) * 8
        cy = (c >> 4) * 8

        for y in range(8):
            for x in range(8):
                v = 0

                # a border, so cell alignment is visible
                if x == 0 or y == 0:
                    v = 16 + (c % 40)

                # inner pattern: a diagonal plus dots derived from the code
                if 1 <= x <= 6 and 1 <= y <= 6:
                    if (x + y) % 7 == (c % 7):
                        v = 200
                    elif (x * (c % 5 + 1) + y) % 6 == 0:
                        v = 90 + (c % 60)

                # a top-left marker pixel makes asymmetric flips obvious
                if x == 1 and y == 1:
                    v = 255

                img[(cy + y) * 128 + cx + x] = v

    return bytes(img)


def qpic(path, w, h, seed):
    data = bytearray(w * h)
    for y in range(h):
        for x in range(w):
            # gradient + a diagonal band, so the quad's orientation is visible
            data[y * w + x] = (x + y + seed * 13) % 256 if (x + y) % 23 > 2 else 255
    with open(path, "wb") as f:
        f.write(struct.pack("<ii", w, h))
        f.write(data)


def wad(path, lumps):
    """WAD2: header + lump data + directory."""
    out = bytearray()
    out += b"WAD2"
    out += struct.pack("<i", 0)          # numlumps, patched later
    out += struct.pack("<i", 0)          # infotableofs, patched later

    directory = bytearray()

    for name, data in lumps:
        ofs = len(out)
        out += data
        if len(out) % 4:
            out += b"\0" * (4 - len(out) % 4)
        directory += struct.pack("<i", ofs)
        directory += struct.pack("<i", len(data))
        directory += struct.pack("<i", len(data))
        directory += struct.pack("<B", 67)   # 'C' = picture
        directory += struct.pack("<B", 0)
        directory += struct.pack("<h", 0)
        directory += name.encode("ascii")[:15].ljust(16, b"\0")

    infotableofs = len(out)
    out += directory
    struct.pack_into("<i", out, 4, len(lumps))
    struct.pack_into("<i", out, 8, infotableofs)

    with open(path, "wb") as f:
        f.write(out)


def main():
    os.makedirs(os.path.join(OUT, "gfx"), exist_ok=True)

    open(os.path.join(OUT, "gfx", "palette.lmp"), "wb").write(pal())
    open(os.path.join(OUT, "gfx", "colormap.lmp"), "wb").write(colormap())

    qpic(os.path.join(OUT, "gfx", "conback.lmp"), 320, 200, 3)

    # pics the engine touches at startup or in the 2D test
    for name, w, h, seed in (
        ("pause.lmp", 64, 64, 1),
        ("loading.lmp", 64, 64, 2),
        ("box_tl.lmp", 8, 8, 4), ("box_tr.lmp", 8, 8, 5),
        ("box_bl.lmp", 8, 8, 6), ("box_br.lmp", 8, 8, 7),
        ("box_ml.lmp", 8, 8, 8), ("box_mr.lmp", 8, 8, 9),
        ("box_tm.lmp", 8, 8, 10), ("box_bm.lmp", 8, 8, 11),
        ("box_mm2.lmp", 8, 8, 12),
    ):
        qpic(os.path.join(OUT, "gfx", name), w, h, seed)

    # gfx.wad: only conchars is really needed; the rest falls back to the failsafe pic
    wad(os.path.join(OUT, "gfx.wad"), [("conchars", conchars())])

    print("wrote synthetic data to", OUT)


main()
