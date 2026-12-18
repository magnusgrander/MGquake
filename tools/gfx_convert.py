#!/usr/bin/env python3
"""
gfx_convert.py - turns Quake picture lumps into picture files for mgquake.

Reads gfx.wad and the gfx/*.lmp pictures from a data folder, a .zip/.pk3, a .pak or a
.wad, and writes:

  OUT/gfx/<name>.png      game and HUD pictures (wad lumps and loose gfx/*.lmp)
  OUT/menu/<name>.png     menu pictures (MENU_PREFIXES below)

Examples:
  python3 gfx_convert.py data/id1/PAK0.zip --out data/id1
  python3 gfx_convert.py data/id1 --format txt --out data/id1
  python3 gfx_convert.py gfx.wad --palette palette.lmp --out mydata/id1

Several inputs may be given; later inputs win, and inside one input a loose gfx/*.lmp
wins over the same name in gfx.wad. The palette is gfx/palette.lmp from the inputs,
or --palette. Palette index 255 (conchars: 0) is written fully transparent, and palette colours get the
engine's brightening, so the converted pictures look the same in game as the lmp originals.

Only the standard library is used (zipfile, zlib, struct).
"""
import argparse
import os
import struct
import sys
import zipfile
import zlib

# menu pictures go to menu/; everything else in gfx/
MENU_PREFIXES = ("bigbox", "box_", "dim_", "help", "mainmenu", "menudot", "menuplyr",
                 "mp_menu", "netmen", "p_", "qplaque", "sp_menu", "ttl_", "vidmodes")

# gfx/*.lmp files that are data, not pictures
NOT_PICTURES = {"palette", "colormap", "pop"}

CONCHARS_SIZE = 128 * 128


def read_wad(data):
    magic, count, ofs = struct.unpack_from("<4sii", data, 0)
    if magic != b"WAD2":
        raise ValueError("not a WAD2 file")
    for i in range(count):
        filepos, disksize, size, typ, comp, pad, raw = struct.unpack_from("<iiiBBH16s", data, ofs + i * 32)
        name = raw.split(b"\0")[0].decode("latin-1").lower()
        yield name, data[filepos:filepos + size]


def read_pak(data):
    magic, ofs, length = struct.unpack_from("<4sii", data, 0)
    if magic != b"PACK":
        raise ValueError("not a PAK file")
    for i in range(length // 64):
        raw, pos, size = struct.unpack_from("<56sii", data, ofs + i * 64)
        yield raw.split(b"\0")[0].decode("latin-1").lower(), data[pos:pos + size]


def collect(path):
    """(wad lumps, loose gfx/*.lmp files) of one input, as lists of (name, bytes)."""
    lumps, loose = [], []
    low = path.lower()

    def add_member(name, data):
        name = name.replace("\\", "/").lower()
        if name == "gfx.wad":
            lumps.extend(read_wad(data))
        elif name.startswith("gfx/") and name.endswith(".lmp") and "/" not in name[4:]:
            loose.append((name[4:-4], data))

    if os.path.isdir(path):
        wad = os.path.join(path, "gfx.wad")
        if os.path.isfile(wad):
            with open(wad, "rb") as f:
                lumps.extend(read_wad(f.read()))
        gfx = os.path.join(path, "gfx")
        if os.path.isdir(gfx):
            for fname in sorted(os.listdir(gfx)):
                if fname.lower().endswith(".lmp"):
                    with open(os.path.join(gfx, fname), "rb") as f:
                        loose.append((fname[:-4].lower(), f.read()))
    elif low.endswith((".zip", ".pk3")):
        with zipfile.ZipFile(path) as z:
            for info in z.infolist():
                add_member(info.filename, z.read(info))
    elif low.endswith(".pak"):
        with open(path, "rb") as f:
            for name, data in read_pak(f.read()):
                add_member(name, data)
    elif low.endswith(".wad"):
        with open(path, "rb") as f:
            lumps.extend(read_wad(f.read()))
    else:
        sys.exit(f"{path}: expected a folder, a .zip/.pk3, a .pak or a .wad")

    return lumps, loose


def qpic(data):
    """(width, height, indices) of a Quake qpic lump, or None if it is not one."""
    if len(data) < 8:
        return None
    w, h = struct.unpack_from("<ii", data, 0)
    if not (0 < w <= 4096 and 0 < h <= 4096) or len(data) < 8 + w * h:
        return None
    return w, h, data[8:8 + w * h]


def picture(name, data):
    """(width, height, indices, transparent index) for one lump, or None."""
    if name == "conchars" and len(data) >= CONCHARS_SIZE:
        return 128, 128, data[:CONCHARS_SIZE], 0      # raw bytes in gfx.wad, 0 is transparent
    p = qpic(data)
    if p:
        return p[0], p[1], p[2], 255                  # qpic, 255 is transparent
    return None


def game_channel(v):
    # the engine brightens every palette colour (VID_PaletteHack in vid_gl.cpp) to make
    # up for bilinear filtering. The same brightening is applied here, so a converted
    # picture looks exactly like the lmp original in game. Full colour files are not
    # brightened by the engine, so they show exactly what they contain.
    return min(255, v + (v * v) // 512)


def to_rgba(indices, transparent, palette):
    brightened = [game_channel(x) for x in range(256)]
    out = bytearray(len(indices) * 4)
    for i, v in enumerate(indices):
        if v == 255 or v == transparent:
            continue                                  # stays 0,0,0,0
        out[i * 4] = brightened[palette[v * 3]]
        out[i * 4 + 1] = brightened[palette[v * 3 + 1]]
        out[i * 4 + 2] = brightened[palette[v * 3 + 2]]
        out[i * 4 + 3] = 255
    return out


def write_png(path, w, h, rgba):
    raw = b"".join(b"\x00" + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))

    def chunk(kind, data):
        return (struct.pack(">I", len(data)) + kind + data
                + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 9))
                + chunk(b"IEND", b""))


def write_txt(path, w, h, indices, transparent):
    lines = ["# palette indices, . is transparent", f"{w} {h}"]
    for y in range(h):
        row = indices[y * w:(y + 1) * w]
        lines.append(" ".join("." if (v == 255 or v == transparent) else str(v) for v in row))
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")


def main():
    ap = argparse.ArgumentParser(description="Convert Quake gfx lumps to mgquake picture files.")
    ap.add_argument("inputs", nargs="+", help="data folder, .zip/.pk3, .pak or .wad (later wins)")
    ap.add_argument("--out", required=True, help="output data folder (gfx/ and menu/ are created in it)")
    ap.add_argument("--format", choices=["png", "txt"], default="png")
    ap.add_argument("--palette", help="palette file (768 bytes) if the inputs have no gfx/palette.lmp")
    args = ap.parse_args()

    palette = None
    if args.palette:
        with open(args.palette, "rb") as f:
            palette = f.read()

    pics = {}
    for path in args.inputs:
        lumps, loose = collect(path)

        for name, data in lumps:
            pic = picture(name, data)
            if pic:
                pics[name] = pic
            else:
                print(f"skipped gfx.wad lump {name}: not a picture")

        for name, data in loose:
            if name == "palette" and len(data) >= 768 and not args.palette:
                palette = data
            if name in NOT_PICTURES or name == "conchars":
                continue
            pic = picture(name, data)
            if pic:
                pics[name] = pic
            else:
                print(f"skipped gfx/{name}.lmp: not a picture")

    if palette is None or len(palette) < 768:
        sys.exit("no palette: give --palette or include gfx/palette.lmp in the inputs")

    counts = {"gfx": 0, "menu": 0}
    for name in sorted(pics):
        w, h, indices, transparent = pics[name]
        folder = "menu" if name.startswith(MENU_PREFIXES) else "gfx"
        target = os.path.join(args.out, folder)
        os.makedirs(target, exist_ok=True)

        if args.format == "png":
            write_png(os.path.join(target, name + ".png"), w, h, to_rgba(indices, transparent, palette))
        else:
            write_txt(os.path.join(target, name + ".txt"), w, h, indices, transparent)

        counts[folder] += 1

    print(f"wrote {counts['gfx']} pictures to {os.path.join(args.out, 'gfx')} "
          f"and {counts['menu']} to {os.path.join(args.out, 'menu')} ({args.format})")


if __name__ == "__main__":
    main()
