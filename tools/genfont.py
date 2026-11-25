#!/usr/bin/env python3
"""Generate kernel/src/font8x16.c dari GNU Unifont (.hex).

Unifont: glyph ASCII 8x16, lisensi GPLv2+ dengan font embedding exception /
OFL — boleh di-embed ke dalam OS.

Pemakaian:
    python tools/genfont.py --hex <unifont.hex.gz> --out kernel/src/font8x16.c
    python tools/genfont.py --hex <unifont.hex.gz> --preview build/font-preview.png
"""
import argparse
import gzip
import struct
import zlib

FIRST, LAST = 0x20, 0x7E


def load_hex(path):
    opener = gzip.open if path.endswith(".gz") else open
    table = {}
    with opener(path, "rt", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if not line or ":" not in line:
                continue
            cp, data = line.split(":", 1)
            table[int(cp, 16)] = bytes.fromhex(data)
    return table


def glyph(table, cp):
    """Ambil 16 byte pertama (kolom kiri) dari glyph 8x16 atau 16x16."""
    raw = table.get(cp)
    if raw is None:
        return bytes(16)
    if len(raw) >= 32:  # glyph 16x16: ambil kolom kiri saja
        return bytes(raw[i * 2] for i in range(16))
    return raw.ljust(16, b"\x00")[:16]


def emit_c(table, out_path):
    lines = [
        "/*",
        " * WowokOS Next - font bitmap 8x16 (ASCII 0x20..0x7E)",
        " * Dihasilkan oleh tools/genfont.py dari GNU Unifont 16.0.01.",
        " * JANGAN diedit manual. Setiap glyph = 16 byte, satu byte per baris,",
        " * bit 7 adalah piksel paling kiri.",
        " */",
        '#include "wos/font.h"',
        "",
        "const uint8_t wos_font8x16[WOS_FONT_GLYPHS][WOS_FONT_HEIGHT] = {",
    ]
    for cp in range(FIRST, LAST + 1):
        g = glyph(table, cp)
        body = ", ".join(f"0x{b:02x}" for b in g)
        ch = chr(cp) if cp != 0x5C else "backslash"
        lines.append(f"    {{ {body} }}, /* 0x{cp:02x} {ch} */")
    lines.append("};")
    lines.append("")
    lines.append("/* Glyph pengganti untuk karakter di luar rentang font. */")
    box = [0xFF, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81,
           0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0x81, 0xFF]
    lines.append("const uint8_t wos_font_fallback[WOS_FONT_HEIGHT] = {")
    lines.append("    " + ", ".join(f"0x{b:02x}" for b in box))
    lines.append("};")
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")


def write_png(path, width, height, rgb):
    raw = b"".join(b"\x00" + bytes(rgb[y * width * 3:(y + 1) * width * 3])
                   for y in range(height))

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def preview(table, path, scale=4):
    cols, rows = 16, 7
    cw, ch = 8 * scale, 16 * scale
    width, height = cols * cw, rows * ch
    rgb = bytearray(width * height * 3)
    for y in range(height):
        for x in range(width):
            i = (y * width + x) * 3
            rgb[i:i + 3] = b"\x10\x10\x10"
    for idx, cp in enumerate(range(FIRST, LAST + 1)):
        g = glyph(table, cp)
        cx, cy = (idx % cols) * cw, (idx // cols) * ch
        for gy in range(16):
            for gx in range(8):
                if g[gy] & (0x80 >> gx):
                    for sy in range(scale):
                        for sx in range(scale):
                            px = cx + gx * scale + sx
                            py = cy + gy * scale + sy
                            if px < width and py < height:
                                i = (py * width + px) * 3
                                rgb[i:i + 3] = b"\xe0\xe0\xe0"
    write_png(path, width, height, rgb)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--hex", required=True)
    ap.add_argument("--out")
    ap.add_argument("--preview")
    args = ap.parse_args()
    table = load_hex(args.hex)
    missing = [cp for cp in range(FIRST, LAST + 1) if cp not in table]
    if missing:
        raise SystemExit(f"glyph hilang: {missing}")
    if args.out:
        emit_c(table, args.out)
        print(f"ok  {args.out}  ({LAST - FIRST + 1} glyph)")
    if args.preview:
        preview(table, args.preview)
        print(f"ok  {args.preview}")


if __name__ == "__main__":
    main()
