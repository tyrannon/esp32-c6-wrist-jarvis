#!/usr/bin/env python3
"""Cut the plasma sun out of 01-home.png and write main/sun_img.c (LVGL 9, RGB565A8).

Python 3 standard library only. The generated .c is committed, so the firmware build never needs Python.
Usage: python3 tools/make_sun.py
"""
import math
import os
import struct
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, "01-home.png")
OUTPUT = os.path.join(ROOT, "main", "sun_img.c")
SIZE = 150
BRIGHT = 56          # a pixel is "lit" when max(r, g, b) is above this
MARGIN = 0.03        # extra room round the bounding box, as a fraction of its side
FADE_START = 0.86    # alpha is full inside this fraction of the radius, then fades to 0 at the edge
SUBSAMPLES = 4       # per axis, when scaling


def read_png(path):
    """Tiny PNG decoder: 8-bit RGB or RGBA, non-interlaced. Returns (width, height, rows of (r, g, b))."""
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
    if depth != 8 or color_type not in (2, 6) or interlace != 0:
        raise ValueError("only 8-bit RGB/RGBA non-interlaced PNGs are supported")
    bpp = 4 if color_type == 6 else 3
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
        if bpp == 4:  # flatten onto black, the mockup's background
            rows.append([(line[i] * line[i + 3] // 255, line[i + 1] * line[i + 3] // 255,
                          line[i + 2] * line[i + 3] // 255) for i in range(0, stride, 4)])
        else:
            rows.append([(line[i], line[i + 1], line[i + 2]) for i in range(0, stride, 3)])
        prev = line
    return width, height, rows


def find_sun(width, height, rows):
    """Bounding box (x0, y0, x1, y1) of the largest connected lit blob: the sun, not the arc or the digits."""
    lit = [[max(px) > BRIGHT for px in row] for row in rows]
    seen = [[False] * width for _ in range(height)]
    best_count, best_box = 0, None
    for sy in range(height):
        for sx in range(width):
            if not lit[sy][sx] or seen[sy][sx]:
                continue
            seen[sy][sx] = True
            stack, count = [(sx, sy)], 0
            x0 = x1 = sx
            y0 = y1 = sy
            while stack:
                x, y = stack.pop()
                count += 1
                x0, x1, y0, y1 = min(x0, x), max(x1, x), min(y0, y), max(y1, y)
                for nx, ny in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
                    if 0 <= nx < width and 0 <= ny < height and lit[ny][nx] and not seen[ny][nx]:
                        seen[ny][nx] = True
                        stack.append((nx, ny))
            if count > best_count:
                best_count, best_box = count, (x0, y0, x1, y1)
    if best_box is None:
        raise ValueError("no bright region found")
    return best_box


def sample(rows, width, height, fx, fy):
    """Bilinear sample at a fractional source position; outside the picture is black."""
    x0, y0 = int(math.floor(fx)), int(math.floor(fy))
    tx, ty = fx - x0, fy - y0
    out = [0.0, 0.0, 0.0]
    for dx, dy, weight in ((0, 0, (1 - tx) * (1 - ty)), (1, 0, tx * (1 - ty)),
                           (0, 1, (1 - tx) * ty), (1, 1, tx * ty)):
        x, y = x0 + dx, y0 + dy
        if 0 <= x < width and 0 <= y < height:
            px = rows[y][x]
            for c in range(3):
                out[c] += px[c] * weight
    return out


def render(width, height, rows, box):
    """Square crop round the box, scaled to SIZE x SIZE, with a soft circular alpha mask."""
    x0, y0, x1, y1 = box
    side = max(x1 - x0 + 1, y1 - y0 + 1) * (1 + 2 * MARGIN)
    left = (x0 + x1 + 1) / 2 - side / 2
    top = (y0 + y1 + 1) / 2 - side / 2
    step = side / SIZE
    radius = SIZE / 2
    pixels, alphas = [], []
    for y in range(SIZE):
        for x in range(SIZE):
            acc = [0.0, 0.0, 0.0]
            for sy in range(SUBSAMPLES):
                for sx in range(SUBSAMPLES):
                    fx = left + (x + (sx + 0.5) / SUBSAMPLES) * step - 0.5
                    fy = top + (y + (sy + 0.5) / SUBSAMPLES) * step - 0.5
                    s = sample(rows, width, height, fx, fy)
                    for c in range(3):
                        acc[c] += s[c]
            n = SUBSAMPLES * SUBSAMPLES
            pixels.append(tuple(min(255, int(round(v / n))) for v in acc))
            dist = math.hypot(x + 0.5 - radius, y + 0.5 - radius) / radius
            if dist <= FADE_START:
                alpha = 1.0
            elif dist >= 1.0:
                alpha = 0.0
            else:
                t = (1.0 - dist) / (1.0 - FADE_START)
                alpha = t * t * (3 - 2 * t)
            alphas.append(int(round(alpha * 255)))
    return pixels, alphas


def write_c(pixels, alphas, box):
    data = bytearray()
    for r, g, b in pixels:
        value = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        data += struct.pack("<H", value)
    data += bytes(alphas)
    lines = [
        "/* Generated by tools/make_sun.py from 01-home.png (sun bounding box %d,%d..%d,%d). Do not edit. */" % box,
        '#include "lvgl.h"',
        "",
        "/* %dx%d RGB565 pixels (little-endian), then %dx%d alpha bytes */" % (SIZE, SIZE, SIZE, SIZE),
        "static const uint8_t sun_img_map[] = {",
    ]
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join("0x%02x" % v for v in data[i:i + 16]) + ",")
    lines += [
        "};",
        "",
        "const lv_image_dsc_t sun_img = {",
        "    .header = {",
        "        .magic = LV_IMAGE_HEADER_MAGIC,",
        "        .cf = LV_COLOR_FORMAT_RGB565A8,",
        "        .flags = 0,",
        "        .w = %d," % SIZE,
        "        .h = %d," % SIZE,
        "        .stride = %d," % (SIZE * 2),
        "    },",
        "    .data_size = sizeof(sun_img_map),",
        "    .data = sun_img_map,",
        "};",
        "",
    ]
    with open(OUTPUT, "w") as f:
        f.write("\n".join(lines))
    return len(data)


def main():
    width, height, rows = read_png(SOURCE)
    box = find_sun(width, height, rows)
    pixels, alphas = render(width, height, rows, box)
    size = write_c(pixels, alphas, box)
    print("source %dx%d, sun box %s (%dx%d), wrote %s (%d bytes of image data)" % (
        width, height, box, box[2] - box[0] + 1, box[3] - box[1] + 1, os.path.relpath(OUTPUT, ROOT), size))


if __name__ == "__main__":
    main()
