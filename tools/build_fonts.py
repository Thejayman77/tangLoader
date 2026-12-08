#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 JSJ Designs LLC
"""Generate tangLoader Console fonts from Terminus 4.49.1 BDF sources.

The generated font data remains OFL-1.1; see fabric/osd/terminus/OFL.TXT.
Run from any directory. --check verifies generated assets without writing.
This script does not modify the separate DOSPGA BIOS font tables.
"""
import argparse
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CONTROL = '\x00☺☻♥♦♣♠•◘○◙♂♀♪♫☼►◄↕‼¶§▬↨↑↓→←∟↔▲▼'


def parse_bdf(path, width, height):
    glyphs = {}
    ascent = None
    lines = iter(path.read_text().splitlines())
    for line in lines:
        if line.startswith('FONTBOUNDINGBOX '):
            w, h, x, y = map(int, line.split()[1:])
            if (w, h, x) != (width, height, 0):
                raise ValueError(f'{path}: unexpected font bounding box')
            ascent = h + y
        elif line.startswith('STARTCHAR '):
            encoding, box, rows = None, None, []
            for entry in lines:
                if entry.startswith('ENCODING '):
                    encoding = int(entry.split()[1])
                elif entry.startswith('BBX '):
                    box = tuple(map(int, entry.split()[1:]))
                elif entry == 'BITMAP':
                    for bits in lines:
                        if bits == 'ENDCHAR':
                            break
                        rows.append(bits)
                    break
            if encoding is None or box is None or ascent is None:
                raise ValueError(f'{path}: incomplete glyph')
            w, h, xoff, yoff = box
            if len(rows) != h:
                raise ValueError(f'{path}: incorrect row count')
            cell = [0] * height
            for y, row in enumerate(rows):
                bits = int(row, 16)
                for x in range(w):
                    if bits & (1 << (len(row) * 4 - 1 - x)):
                        px, py = xoff + x, ascent - yoff - h + y
                        if not (0 <= px < width and 0 <= py < height):
                            raise ValueError(f'{path}: clipped glyph {encoding}')
                        cell[py] |= 1 << (width - 1 - px)
            glyphs[encoding] = cell
    return glyphs


def cp437(code):
    if code < 32:
        return ord(CONTROL[code])
    return 0x2302 if code == 127 else ord(bytes([code]).decode('cp437'))


def generate():
    source = ROOT / 'fabric/osd/terminus'
    small = parse_bdf(source / 'ter-u16n.bdf', 8, 16)
    large = parse_bdf(source / 'ter-u24n.bdf', 12, 24)
    small_cells = [[0] * 16] + [small[cp437(c)] for c in range(1, 256)]
    small_cells[1] = [255] + [0] * 15  # OSD divider, not a DOS glyph
    large_cells = [large[c] if 32 <= c <= 126 else [0] * 24 for c in range(128)]
    large_cells[1] = [4095] + [0] * 23
    small_text = ''.join(f'{r:02X}\n' for cell in small_cells for r in cell)
    words = [f'{r:03X}' for cell in large_cells for r in cell + [0] * 8]
    large_text = '\n'.join(' '.join(words[i:i + 16]) for i in range(0, len(words), 16)) + '\n'
    return {'font8x16.hex': small_text, 'font12x24.hex': large_text}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    for name, text in generate().items():
        path = ROOT / 'fabric/osd' / name
        if args.check:
            if path.read_text() != text:
                raise SystemExit(f'{name}: generated asset differs')
        else:
            path.write_text(text)
        print(f'{name}: {len(text.split())} words, {"verified" if args.check else "written"}')


if __name__ == '__main__':
    main()
