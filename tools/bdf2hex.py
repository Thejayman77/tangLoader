#!/usr/bin/env python3
"""Convert a 12x24 BDF to the menu core's memory layout.
For the active font set and its license, use tools/build_fonts.py.
This utility also supports the retained historical Spleen BDF.

  bdf2hex.py input-12x24.bdf output.hex

Output: 128 glyphs (codes 0-127) x 32 lines (24 used, 8 zero), one 12-bit
word per line (3 hex digits, bit 11 = the leftmost pixel), for $readmemh at
{code[6:0], line[4:0]}. Code 1 is the menu's divider (a line along the
cell's top, as in font8x16.hex); other codes without a glyph are blank.
"""
import sys

W, H, LINES = 12, 24, 32


def parse(path):
    glyphs, asc = {}, None
    it = iter(open(path, encoding="latin-1").read().splitlines())
    for line in it:
        f = line.split()
        if not f:
            continue
        if f[0] == "FONTBOUNDINGBOX":
            fw, fh, fx, fy = map(int, f[1:5])
            assert (fw, fh) == (W, H), "not a 12x24 font"
            asc = fh + fy  # rows above the baseline
        elif f[0] == "STARTCHAR":
            enc, bbx, rows = None, None, []
            for line in it:
                g = line.split()
                if g[0] == "ENCODING":
                    enc = int(g[1])
                elif g[0] == "BBX":
                    bbx = list(map(int, g[1:5]))
                elif g[0] == "BITMAP":
                    for line in it:
                        if line.strip() == "ENDCHAR":
                            break
                        rows.append(line.strip())
                    break
            if enc is None or enc > 127:
                continue
            bw, bh, bx, by = bbx
            cell = [0] * H
            top = asc - by - bh
            for i, hx in enumerate(rows):
                bits = int(hx, 16) << 0
                nb = len(hx) * 4
                for x in range(bw):
                    if bits >> (nb - 1 - x) & 1:
                        px, py = bx + x, top + i
                        if 0 <= px < W and 0 <= py < H:
                            cell[py] |= 1 << (W - 1 - px)
            glyphs[enc] = cell
    return glyphs


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    g = parse(argv[1])
    g[1] = [0xFFF] + [0] * (H - 1)  # the divider
    out = []
    for code in range(128):
        cell = g.get(code, [0] * H) if code >= 32 or code == 1 else [0] * H
        out += [f"{v:03X}" for v in cell + [0] * (LINES - H)]
    with open(argv[2], "w") as f:
        for i in range(0, len(out), 16):
            f.write(" ".join(out[i:i + 16]) + "\n")
    print(f"{argv[2]}: {len([c for c in range(32, 127) if c in g])} printable glyphs")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
