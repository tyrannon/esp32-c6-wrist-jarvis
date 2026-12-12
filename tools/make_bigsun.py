#!/usr/bin/env python3
"""Turn sun-360.png (the big sun, 360 x 360, transparent outside its glow) into main/bigsun_img.c (LVGL 9, RGB565A8).

Python 3 standard library only. The generated .c is committed, so the firmware build never needs Python.
The array is `const`: it stays in flash (about 390 KB) and LVGL draws straight from it, never from a RAM copy.

Two things are settled here so the watch does not have to care:
- a fully transparent pixel is stored black (a turned or zoomed edge blends toward black, the screen's own colour);
- every pixel is kept WARM (red >= green >= blue). Nearly all of the art already is; the few that are not are
  clamped. That is what keeps the night sun an ember: tinting a warm pixel toward #7A2A08 can never turn teal.
  The script checks the night colour of every pixel with the same arithmetic LVGL uses and refuses to write a
  file that would break it.
Usage: python3 tools/make_bigsun.py
"""
import os
import struct
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, "sun-360.png")
OUTPUT = os.path.join(ROOT, "main", "bigsun_img.c")
SIZE = 360
EMBER = (0x7A, 0x2A, 0x08)  # main/watch_sun.h WS_COLOR_EMBER
NIGHT_TINT = 120            # main/watch_sun.h WS_NIGHT_TINT (of 255)
PER_LINE = 24


def read_png_rgba(path):
    """Tiny PNG decoder: 8-bit RGBA, non-interlaced. Returns (width, height, rows of bytearray RGBA)."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG file")
    pos, header, idat = 8, None, []
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            header = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat.append(body)
        elif kind == b"IEND":
            break
        pos += 12 + length
    if header is None:
        raise ValueError("PNG has no IHDR")
    width, height, depth, color_type, _, _, interlace = header
    if depth != 8 or color_type != 6 or interlace != 0:
        raise ValueError("only 8-bit RGBA non-interlaced PNGs are supported")
    bpp = 4
    stride = width * bpp
    raw = zlib.decompress(b"".join(idat))
    if len(raw) != height * (stride + 1):
        raise ValueError("unexpected PNG data size")

    rows, prev = [], bytearray(stride)
    for y in range(height):
        start = y * (stride + 1)
        filt = raw[start]
        line = bytearray(raw[start + 1:start + 1 + stride])
        if filt == 1:
            for i in range(bpp, stride):
                line[i] = (line[i] + line[i - bpp]) & 0xFF
        elif filt == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif filt == 3:
            for i in range(stride):
                left = line[i - bpp] if i >= bpp else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif filt == 4:
            for i in range(stride):
                a = line[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pred = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pred) & 0xFF
        elif filt != 0:
            raise ValueError("bad PNG filter type %d" % filt)
        rows.append(line)
        prev = line
    return width, height, rows


def expand565(value):
    """RGB565 -> 8 bits per channel (the usual bit replication)."""
    r5, g6, b5 = (value >> 11) & 0x1F, (value >> 5) & 0x3F, value & 0x1F
    return (r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4), (b5 << 3) | (b5 >> 2)


def recolor565(value, rgb, mix):
    """LVGL 9.5's RGB565 recolor (lv_draw_sw_img.c recolor()); the same as ws_recolor565 in main/watch_sun.c."""
    inv = 255 - mix
    r = ((rgb[0] >> 3) * mix + ((value >> 11) & 0x1F) * inv) >> 8
    g = ((rgb[1] >> 2) * mix + ((value >> 5) & 0x3F) * inv) >> 8
    b = ((rgb[2] >> 3) * mix + (value & 0x1F) * inv) >> 8
    return (r << 11) | (g << 5) | b


def is_warm(value):
    r8, g8, b8 = expand565(value)
    return r8 >= g8 >= b8


def warm565(r, g, b):
    """The RGB565 value of a warm pixel that is still warm on the panel, by day and after the night tint.
    Green has one more bit than red and blue, so rounding alone can put it a hair above red: step it down."""
    r5, g6, b5 = r >> 3, g >> 2, b >> 3
    while True:
        value = (r5 << 11) | (g6 << 5) | b5
        r8, g8, b8 = expand565(value)
        n8 = expand565(recolor565(value, EMBER, NIGHT_TINT))
        if g6 > 0 and (g8 > r8 or n8[1] > n8[0]):
            g6 -= 1
        elif b5 > 0 and (b8 > g8 or n8[2] > n8[1]):
            b5 -= 1
        else:
            return value


def convert(rows):
    colors, alphas = [], bytearray()
    clamped = lit = 0
    for line in rows:
        for i in range(0, len(line), 4):
            r, g, b, a = line[i], line[i + 1], line[i + 2], line[i + 3]
            if a == 0:
                r = g = b = 0
            else:
                lit += 1
                if g > r or b > g:
                    clamped += 1
                    g = min(g, r)
                    b = min(b, g)
            value = warm565(r, g, b)
            if not (is_warm(value) and is_warm(recolor565(value, EMBER, NIGHT_TINT))):
                raise ValueError("a pixel is not warm: %d,%d,%d -> 0x%04x" % (r, g, b, value))
            colors.append(value)
            alphas.append(a)
    return colors, alphas, lit, clamped


def write_c(colors, alphas):
    data = bytearray()
    for value in colors:
        data += struct.pack("<H", value)
    data += alphas
    lines = [
        "/* Generated by tools/make_bigsun.py from sun-360.png. Do not edit. */",
        '#include "lvgl.h"',
        "",
        "/* %dx%d RGB565 pixels (little-endian), then %dx%d alpha bytes. const: it lives in flash and is drawn from"
        % (SIZE, SIZE, SIZE, SIZE),
        " * there (about %d KB that must never be copied to RAM). */" % (len(data) // 1024),
        "static const uint8_t bigsun_img_map[] = {",
    ]
    for i in range(0, len(data), PER_LINE):
        lines.append("    " + ",".join("0x%02x" % v for v in data[i:i + PER_LINE]) + ",")
    lines += [
        "};",
        "",
        "const lv_image_dsc_t bigsun_img = {",
        "    .header = {",
        "        .magic = LV_IMAGE_HEADER_MAGIC,",
        "        .cf = LV_COLOR_FORMAT_RGB565A8,",
        "        .flags = 0,",
        "        .w = %d," % SIZE,
        "        .h = %d," % SIZE,
        "        .stride = %d," % (SIZE * 2),
        "    },",
        "    .data_size = sizeof(bigsun_img_map),",
        "    .data = bigsun_img_map,",
        "};",
        "",
    ]
    with open(OUTPUT, "w") as f:
        f.write("\n".join(lines))
    return len(data)


def main():
    width, height, rows = read_png_rgba(SOURCE)
    if (width, height) != (SIZE, SIZE):
        raise ValueError("sun-360.png must be %d x %d, not %d x %d" % (SIZE, SIZE, width, height))
    colors, alphas, lit, clamped = convert(rows)
    size = write_c(colors, alphas)
    print("source %dx%d, %d pixels with light, %d clamped to warm, wrote %s (%d bytes of image data)" % (
        width, height, lit, clamped, os.path.relpath(OUTPUT, ROOT), size))


if __name__ == "__main__":
    main()
