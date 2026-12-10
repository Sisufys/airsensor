#!/usr/bin/env python3
"""
Generate components/gfx/fonts.c (1-bit bitmap fonts for the e-paper) from Montserrat.

Usage:  python3 tools/gen_fonts.py [output.c]        (needs Pillow with FreeType)

Two sources, chosen per font:
  "lvgl" - LVGL's pre-rendered Montserrat Medium (4 bpp anti-aliased, one file per pixel
           size) converted to 1 bit with a threshold. Best shapes for small text (1 px strokes).
           A high threshold gives thin, even strokes. A few glyphs lose a stroke that is
           split across two pixels at that threshold (e.g. the right stem of a 10 px "M"),
           so they get a lower threshold of their own (THRESHOLD_OVERRIDES).
  "ttf"  - the Montserrat TrueType font rasterised by FreeType in monochrome mode with
           hinting, which snaps stems to whole pixels: even 2 px strokes for larger text.
  "pixel"- a pixel font (Departure Mono, by Helena Zhang) rendered at its native size
           (11 px: 8 px capitals), so every pixel is as designed; monospaced with an advance
           of 6 px (PIXEL_TRACKING tightens the native 7 px).
  "bdf"  - a BDF bitmap font used as is, e.g. Terminus (fetched with terminus_path();
           currently unused; the clock uses g_font_cell_20 like the temperature/humidity).

Downloads are cached in tools/lvgl_fonts/ and tools/ttf/ (Montserrat, Departure Mono and
Terminus: SIL Open Font License 1.1, LVGL: MIT License).

Each output font places the top of the capital letters `top` pixels below the text y
coordinate, so the UI layout in main/ui.c does not depend on the font size.
"""
import os
import re
import sys
import urllib.request

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
LVGL_CACHE = os.path.join(HERE, "lvgl_fonts")
LVGL_URL = "https://raw.githubusercontent.com/lvgl/lvgl/master/src/font/lv_font_montserrat_{size}.c"
TTF_CACHE = os.path.join(HERE, "ttf")
TTF_URL = "https://raw.githubusercontent.com/JulietaUla/Montserrat/master/fonts/ttf/Montserrat-{weight}.ttf"
TERMINUS_TGZ = "https://sourceforge.net/projects/terminus-font/files/terminus-font-4.49/terminus-font-4.49.1.tar.gz/download"
DEPARTURE_ZIP = "https://github.com/rektdeckard/departure-mono/releases/download/v1.500/DepartureMono-1.500.zip"

ASCII = [chr(c) for c in range(0x20, 0x7F)] + ["°"]
DIGITS = list(" -.0123456789")

# output name, source, pixel size, top padding, threshold (lvgl) / weight (ttf) / file (pixel),
# charset. The tops keep each font's baseline where the layout in main/ui.c expects it.
FONTS = [
    ("g_font_xs_10",   "pixel", 11, 0, "DepartureMono-Regular.otf", ASCII),  # labels, graph, units
    ("g_font_sm_12",   "pixel", 11, 2, "DepartureMono-Regular.otf", ASCII),  # date, weather lines
    ("g_font_cell_20", "ttf",  20, 1, "Medium", ASCII),     # cell values, 2 px strokes
    ("g_font_co2_38",  "ttf",  40, 0, "Medium", DIGITS),    # big CO2 number
    ("g_font_pm_28",   "ttf",  28, 0, "Medium", DIGITS),    # overview PM values
    ("g_font_co2_54",  "ttf",  54, 0, "Medium", DIGITS),    # overview CO2 number
]


# Extra advance for the pixel font (Departure Mono's README suggests adjusting the tracking).
PIXEL_TRACKING = -1

# Glyphs that lose a stroke at the font's threshold, with the threshold they get instead
# (pixel size -> {char: threshold}). Found by checking full glyph sheets.
THRESHOLD_OVERRIDES = {
    10: {")": 7, ",": 7, '"': 6, "'": 6, "c": 7},
}

# Glyphs no threshold gets right (a stroke split evenly over two pixels), drawn by hand.
# They take the position (left bearing, top) of the full glyph and its advance.
GLYPH_PIXELS = {
    10: {
        "M": ["#.....#",
              "##...##",
              "#.#.#.#",
              "#..#..#",
              "#.....#",
              "#.....#",
              "#.....#"],
        "°": [".##.",
              "#..#",
              "#..#",
              ".##."],
    },
    12: {
        "°": [".##.",
              "#..#",
              "#..#",
              ".##."],
    },
}


def fetch(url, path):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    if not os.path.exists(path):
        print(f"downloading {url} ...")
        urllib.request.urlretrieve(url, path)
    return path


# ---------------------------------------------------------------- glyph = (rows, ofs_x, top, adv)
# rows: list of 0/1 lists (cropped), ofs_x: left bearing, top: glyph top row relative to the
# baseline (negative = above), adv: advance width in pixels.

def crop(rows, ox, top):
    while rows and not any(rows[0]):
        rows.pop(0)
        top += 1
    while rows and not any(rows[-1]):
        rows.pop()
    if not rows:
        return [], 0, 0
    while not any(r[0] for r in rows):
        rows = [r[1:] for r in rows]
        ox += 1
    while not any(r[-1] for r in rows):
        rows = [r[:-1] for r in rows]
    return rows, ox, top


def lvgl_glyphs(size, threshold, charset, overrides=None):
    src = open(fetch(LVGL_URL.format(size=size),
                     os.path.join(LVGL_CACHE, f"lv_font_montserrat_{size}.c")), encoding="utf-8").read()
    bm_block = re.sub(r"/\*.*?\*/", "", src.split("glyph_bitmap[] = {", 1)[1].split("};", 1)[0], flags=re.S)
    bitmap = [int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{1,2})", bm_block)]
    dsc_block = src.split("glyph_dsc[] = {", 1)[1].split("};", 1)[0]
    dscs = [tuple(int(v) for v in m) for m in re.findall(
        r"\.bitmap_index = (\d+), \.adv_w = (\d+), \.box_w = (\d+), \.box_h = (\d+), "
        r"\.ofs_x = (-?\d+), \.ofs_y = (-?\d+)", dsc_block)]
    cp_to_id = {}
    for start, length, gid_start, ulist in re.findall(
            r"\.range_start = (\d+), \.range_length = (\d+), \.glyph_id_start = (\d+),\s*"
            r"\.unicode_list = (\w+)", src):
        start, length, gid_start = int(start), int(length), int(gid_start)
        if ulist == "NULL":
            for i in range(length):
                cp_to_id[start + i] = gid_start + i
        else:
            ul_block = src.split(f"{ulist}[] = {{", 1)[1].split("};", 1)[0]
            for i, ofs in enumerate(re.findall(r"0x([0-9a-fA-F]+)", ul_block)):
                cp_to_id[start + int(ofs, 16)] = gid_start + i

    out = {}
    for ch in charset:
        idx, adv_w, bw, bh, ox, oy = dscs[cp_to_id[ord(ch)]]
        px = [(bitmap[idx + i // 2] >> 4) if i % 2 == 0 else (bitmap[idx + i // 2] & 0x0F)
              for i in range(bw * bh)]  # 4 bpp, packed continuously, high nibble first

        t = (overrides or {}).get(ch, threshold)
        rows = [[1 if px[r * bw + c] >= t else 0 for c in range(bw)] for r in range(bh)]
        rows, gx, top = crop(rows, ox, -(oy + bh))
        hand = GLYPH_PIXELS.get(size, {}).get(ch)
        if hand:  # positioned like the full (low threshold) glyph
            _, gx, top = crop([[1 if px[r * bw + c] >= 3 else 0 for c in range(bw)] for r in range(bh)],
                              ox, -(oy + bh))
            rows = [[1 if p == "#" else 0 for p in r] for r in hand]
        out[ch] = (rows, gx, top, (adv_w + 8) // 16)
    return out


def departure_path(name):
    path = os.path.join(TTF_CACHE, name)
    if not os.path.exists(path):
        import io
        import zipfile
        print(f"downloading {DEPARTURE_ZIP} ...")
        data = urllib.request.urlopen(DEPARTURE_ZIP).read()
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            for member in z.namelist():
                base = os.path.basename(member)
                if base in (name, "LICENSE"):
                    out = path if base == name else os.path.join(TTF_CACHE, "DepartureMono-LICENSE.txt")
                    os.makedirs(TTF_CACHE, exist_ok=True)
                    with open(out, "wb") as f:
                        f.write(z.read(member))
    return path


def terminus_path(name):
    path = os.path.join(TTF_CACHE, name)
    if not os.path.exists(path):
        import io
        import tarfile
        print(f"downloading {TERMINUS_TGZ} ...")
        data = urllib.request.urlopen(TERMINUS_TGZ).read()
        with tarfile.open(fileobj=io.BytesIO(data)) as t:
            for member in t.getmembers():
                base = os.path.basename(member.name)
                if base in (name, "OFL.TXT"):
                    out = path if base == name else os.path.join(TTF_CACHE, "Terminus-LICENSE.txt")
                    os.makedirs(TTF_CACHE, exist_ok=True)
                    with open(out, "wb") as f:
                        f.write(t.extractfile(member).read())
    return path


def bdf_glyphs(path, charset):
    """Glyphs of a BDF bitmap font, as is."""
    glyphs, enc, lines = {}, None, open(path, encoding="latin-1").read().splitlines()
    i = 0
    while i < len(lines):
        f = lines[i].split()
        if f and f[0] == "ENCODING":
            enc = int(f[1])
        elif f and f[0] == "DWIDTH":
            adv = int(f[1])
        elif f and f[0] == "BBX":
            w, h, xo, yo = map(int, f[1:5])
        elif f and f[0] == "BITMAP":
            rows = []
            for line in lines[i + 1:i + 1 + h]:
                v, nbits = int(line, 16), len(line) * 4
                rows.append([(v >> (nbits - 1 - k)) & 1 for k in range(w)])
            if enc is not None and chr(enc) in charset:
                glyphs[chr(enc)] = crop(rows, xo, -(yo + h)) + (adv,)
            i += h
        i += 1
    return glyphs


def ttf_glyphs(size, font_path, charset):
    font = ImageFont.truetype(font_path, size, layout_engine=ImageFont.Layout.BASIC)
    out = {}
    pad = size * 2
    for ch in charset:
        img = Image.new("1", (size * 4, size * 4), 0)
        d = ImageDraw.Draw(img)
        d.fontmode = "1"  # FreeType monochrome rendering with hinting
        d.text((pad, pad), ch, font=font, fill=1, anchor="ls")  # origin on the baseline
        rows = [[img.getpixel((x, y)) for x in range(img.width)] for y in range(img.height)]
        rows, gx, top = crop(rows, -pad, -pad)
        out[ch] = (rows, gx, top, round(font.getlength(ch, mode="1")))
    return out


def convert(source, size, top, param, charset):
    render_set = sorted(set(charset) | {"H"}, key=ord)  # "H" gives the cap height
    if source == "lvgl":
        glyphs = lvgl_glyphs(size, param, render_set, THRESHOLD_OVERRIDES.get(size))
    elif source == "pixel":
        glyphs = ttf_glyphs(size, departure_path(param), render_set)
        # Tighter tracking: the 5 px wide glyphs get a 1 px gap (advance 6) instead of 2 px,
        # so labels fit the narrow cells. Glyphs are shifted left so they stay centred.
        glyphs = {ch: (rows, ox - (1 if ox > 0 and rows and ox + len(rows[0]) > adv - 1 else 0),
                       top, adv + PIXEL_TRACKING)
                  for ch, (rows, ox, top, adv) in glyphs.items()}
    elif source == "bdf":
        glyphs = bdf_glyphs(terminus_path(param), render_set)
    else:
        glyphs = ttf_glyphs(size, fetch(TTF_URL.format(weight=param),
                                        os.path.join(TTF_CACHE, f"Montserrat-{param}.ttf")), render_set)
    baseline = top - glyphs["H"][2]  # text y -> baseline distance

    bitmap, out, lowest = [], [], 0
    for ch in sorted(charset, key=ord):
        rows, ox, gtop, adv = glyphs[ch]
        bh = len(rows)
        bw = len(rows[0]) if rows else 0
        offset = len(bitmap) if bw else 0
        for r in rows:
            for bx in range(0, bw, 8):
                byte = 0
                for i, p in enumerate(r[bx:bx + 8]):
                    if p:
                        byte |= 0x80 >> i
                bitmap.append(byte)
        y_off = baseline + gtop if bh else 0
        lowest = max(lowest, y_off + bh)
        out.append((ord(ch), bw, bh, ox, y_off, adv, offset))
    return bitmap or [0], out, lowest


def main():
    dst = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "components", "gfx", "fonts.c")
    parts = ["// Generated by tools/gen_fonts.py - do not edit by hand.\n"
             "// Glyphs from Montserrat and Departure Mono (SIL Open Font License 1.1): see THIRD_PARTY_NOTICES.md.\n"
             '#include "fonts.h"\n']
    for name, source, size, top, param, charset in FONTS:
        bitmap, glyphs, lh = convert(source, size, top, param, charset)
        desc = {"lvgl": f"LVGL Montserrat Medium {size} px, threshold {param}",
                "pixel": f"{param[:-4]} {size} px (pixel font)",
                "bdf": f"{param} (bitmap font)",
                "ttf": f"Montserrat {param} {size} px, hinted monochrome"}[source]
        parts.append(f"\n// {desc}\nstatic const uint8_t s_{name}_bitmap[] = {{")
        for i in range(0, len(bitmap), 16):
            parts.append("\n    " + ", ".join(f"0x{b:02X}" for b in bitmap[i:i + 16]) + ",")
        parts.append("\n};\n")
        parts.append(f"\nstatic const gfx_glyph_t s_{name}_glyphs[] = {{\n")
        for cp, w, h, xo, yo, adv, off in glyphs:
            parts.append(f"    {{0x{cp:04X}, {w}, {h}, {xo}, {yo}, {adv}, {off}}},\n")
        parts.append("};\n")
        parts.append(f"\nconst gfx_font_t {name} = {{\n    .line_height = {lh},\n"
                     f"    .glyph_count = {len(glyphs)},\n    .glyphs = s_{name}_glyphs,\n"
                     f"    .bitmap = s_{name}_bitmap,\n}};\n")
    with open(dst, "w") as f:
        f.write("".join(parts))
    print(f"wrote {dst}")


if __name__ == "__main__":
    main()
