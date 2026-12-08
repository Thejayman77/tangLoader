#!/usr/bin/env python3
"""Make home-screen pictures (.TLB) for the menu core (docs/THEMES.md).

Backgrounds (1024x600):
  mkbg.py picture.png NES.TLB       any picture, scaled to 1024x600 and reduced
                                    to 256 colors (needs Pillow)
  mkbg.py --demo light NES.TLB      a generated placeholder (no Pillow needed):
  mkbg.py --demo dark  "Atari 2600.TLB"   light, dark
Logos (at most 192x140) and titles (at most 784x48), color 0 see-through:
  mkbg.py --logo picture.png "NES logo.TLB"     a picture (its transparency kept),
                                                fitted into 192x140 (needs Pillow)
  mkbg.py --demo-logo NES "NES logo.TLB"        text in a chunky placeholder style
  mkbg.py --title "Nintendo Entertainment System" "NES title.TLB" [RRGGBB]
                                                tangLoader Console 12x24 at 2x (24x48), as the
                                                menu's text titles (color c8ced6)

The file goes on the card as N:/THEMES/DEFAULT/<system name>.TLB, the
system named as on the home screen (characters FAT refuses become '_'),
for example with the web API:
  curl -H "X-TangLoader: 1" -X POST --data-binary @NES.TLB "http://<board>/api/card/file?path=0:/THEMES/DEFAULT/NES.TLB"

Format (main/bg.h): 512-byte header ("TLBG", version 1, width, height as
16-bit little-endian, the rest zero), 256 palette entries of R, G, B, 0,
then width x height palette indices, row by row.
"""
import struct
import sys

W, H = 1024, 600


def write_tlb(path, palette, pixels, w=W, h=H):
    palette = list(palette) + [(0, 0, 0)] * (256 - len(palette))
    assert len(palette) == 256 and len(pixels) == w * h
    hdr = b"TLBG" + bytes([1, 0]) + struct.pack("<HH", w, h)
    hdr += bytes(512 - len(hdr))
    pal = b"".join(bytes([r, g, b, 0]) for r, g, b in palette)
    with open(path, "wb") as f:
        f.write(hdr + pal + bytes(pixels))


def ramp(a, b, n):
    return [tuple(round(a[k] + (b[k] - a[k]) * i / (n - 1)) for k in range(3)) for i in range(n)]


def demo(kind):
    """A soft diagonal gradient with a faint grid (light) or bands (dark)."""
    if kind == "light":
        pal = ramp((236, 232, 226), (176, 168, 160), 224) + ramp((200, 40, 40), (120, 20, 20), 32)
    else:
        pal = ramp((10, 24, 48), (30, 90, 120), 224) + ramp((60, 150, 170), (20, 70, 90), 32)
    pix = bytearray(W * H)
    for y in range(H):
        row = y * W
        for x in range(W):
            t = (x * 0.6 + y) / (W * 0.6 + H)
            i = int(t * 223)
            if kind == "light" and (x % 64 == 0 or y % 64 == 0):
                i = 224 + int(t * 31)  # grid lines in the accent color
            elif kind == "dark" and (y // 24) % 5 == 0 and (x + y) % 6 < 3:
                i = 224 + int(t * 31)  # dotted bands
            pix[row + x] = i
    return pal, pix


def convert(png):
    from PIL import Image  # pip install pillow

    im = Image.open(png).convert("RGB").resize((W, H), Image.LANCZOS)
    q = im.quantize(256, dither=Image.Dither.FLOYDSTEINBERG)
    p = q.getpalette()[: 256 * 3]
    p += [0] * (256 * 3 - len(p))
    return [tuple(p[i * 3 : i * 3 + 3]) for i in range(256)], q.tobytes()


FONT_HEX = __import__("os").path.join(__import__("os").path.dirname(__file__), "../fabric/osd/font8x16.hex")


def font():
    return [int(v, 16) for v in open(FONT_HEX).read().split()]


def text_image(text, scale, colors, shadow):
    """text in the menu font at scale; colors(row 0-15) -> palette index;
    shadow: index of a 1-step shadow (down-right), or None. Index 0 is clear."""
    f = font()
    w, h = 8 * scale * len(text) + (scale if shadow else 0), 16 * scale + (scale if shadow else 0)
    pix = bytearray(w * h)
    for layer in ((1, shadow), (0, None)) if shadow else ((0, None),):
        off, idx = layer
        for k, ch in enumerate(text):
            code = ord(ch) if ord(ch) < 256 else 63
            for fy in range(16):
                bits = f[code * 16 + fy]
                for fx in range(8):
                    if bits & (0x80 >> fx):
                        for yy in range(scale):
                            for xx in range(scale):
                                x = (k * 8 + fx) * scale + xx + off * scale
                                y = fy * scale + yy + off * scale
                                pix[y * w + x] = idx if idx is not None else colors(fy)
    return w, h, pix


FONT12_HEX = __import__("os").path.join(__import__("os").path.dirname(__file__), "../fabric/osd/font12x24.hex")


def title(text, rgb):
    """the text in the active 12x24 font at 2x: what the menu draws for a title
    without a picture (fabric/menu/tl_text.v, size 3), color index 1"""
    col = tuple(int(rgb[i:i + 2], 16) for i in (0, 2, 4))
    f = [int(v, 16) for v in open(FONT12_HEX).read().split()]
    text = text[:784 // 24]
    w, h = 24 * len(text), 48
    pix = bytearray(w * h)
    for k, ch in enumerate(text):
        code = ord(ch) & 127
        for fy in range(24):
            bits = f[code * 32 + fy]
            for fx in range(12):
                if bits & (0x800 >> fx):
                    for yy in range(2):
                        for xx in range(2):
                            pix[(fy * 2 + yy) * w + (k * 12 + fx) * 2 + xx] = 1
    return w, h, [(0, 0, 0), col], pix


def demo_logo(text):
    """chunky letters, a white-to-red ramp down them, a dark shadow"""
    scale = max(2, min(7, 192 // (8 * len(text) + 1), 140 // 17))
    ramp = [(255, int(250 - 150 * t / 15), int(245 - 170 * t / 15)) for t in range(16)]
    w, h, pix = text_image(text, scale, lambda fy: 1 + fy, 17)
    return w, h, [(0, 0, 0)] + ramp + [(10, 10, 14)], pix


def logo(png):
    from PIL import Image

    im = Image.open(png).convert("RGBA")
    im.thumbnail((192, 140), Image.LANCZOS)
    w, h = im.size
    alpha = im.getchannel("A")
    q = im.convert("RGB").quantize(255, dither=Image.Dither.FLOYDSTEINBERG)
    p = q.getpalette()[: 255 * 3]
    pal = [(0, 0, 0)] + [tuple(p[i * 3:i * 3 + 3]) for i in range(len(p) // 3)]
    idx = q.tobytes()
    a = alpha.tobytes()
    pix = bytes(0 if a[i] < 128 else idx[i] + 1 for i in range(w * h))
    return w, h, pal, pix


def main(argv):
    if len(argv) in (4, 5) and argv[1] == "--title":
        w, h, pal, pix = title(argv[2], argv[4] if len(argv) == 5 else "c8ced6")
        write_tlb(argv[3], pal, pix, w, h)
        print(f"{argv[3]}: {w}x{h}")
        return 0
    if len(argv) == 4 and argv[1] in ("--logo", "--demo-logo"):
        w, h, pal, pix = logo(argv[2]) if argv[1] == "--logo" else demo_logo(argv[2])
        write_tlb(argv[3], pal, pix, w, h)
        print(f"{argv[3]}: {w}x{h}")
        return 0
    if len(argv) == 4 and argv[1] == "--demo" and argv[2] in ("light", "dark"):
        pal, pix = demo(argv[2])
        out = argv[3]
    elif len(argv) == 3:
        pal, pix = convert(argv[1])
        out = argv[2]
    else:
        print(__doc__)
        return 2
    write_tlb(out, pal, pix)
    print(f"{out}: {W}x{H}, {512 + 1024 + W * H} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
