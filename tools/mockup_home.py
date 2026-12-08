"""The home-screen layout approved 2026-12-03 (docs/THEMES.md "Layout"):
an NES mockup, drawn the way the menu core can: 1024x600, the
8x16 VGA font at 2x on the 64x18 cell grid (y 12..588), panels as the
picture at 1/2 (tl_bg dim 0), the box art at 1x, the background reduced
to 256 colors. Writes mockup.png (as designed) and MOCKUP.TLB (for the TV:
`bg preview`). Needs Pillow + numpy and a box-art file CONTRA.ART from the card
(INFO/CONTRA.ART; game art stays out of git) in the current folder.
"""
import struct, sys
import numpy as np
from PIL import Image

W, H = 1024, 600
FONT = [int(l, 16) for l in open(__import__("os").path.join(__import__("os").path.dirname(__file__), "../fabric/osd/font8x16.hex")).read().split()]
CW, CH, Y0 = 16, 32, 12  # 2x cells

# ---------------------------------------------------------------- the art (dark, designed around the layout)
yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
base = np.stack([np.full((H, W), 8.0), np.full((H, W), 10.0), np.full((H, W), 18.0)], -1)
base += (yy / H)[..., None] * np.array([6, 4, 10])                       # a little lift toward the bottom
def glow(cx, cy, r, col, k=1.0):
    d = np.sqrt((xx - cx) ** 2 + ((yy - cy) * 1.25) ** 2) / r
    return (np.exp(-d * d) * k)[..., None] * np.array(col, np.float32)
art = base + glow(940, 20, 330, [110, 22, 30]) + glow(1010, 360, 220, [40, 16, 60], 0.8) + glow(560, -80, 300, [40, 16, 22], 0.6)
# a perspective floor grid, lower right, fading out toward the lists
hz = 430
floor = yy > hz
z = np.where(floor, 1.0 / np.maximum(yy - hz, 1), 0)
gx = np.abs(((xx - 880) * z * 40) % 1 - 0.5) < 0.06
gy = np.abs((z * 900) % 1 - 0.5) < 0.08
fade = np.clip((xx - 640) / 300, 0, 1) * np.clip((yy - hz) / 120, 0, 1)
art += ((gx | gy) & floor)[..., None] * fade[..., None] * np.array([150, 40, 70])
# stars in the header and right side
rng = np.random.default_rng(7)
for _ in range(220):
    x, y = rng.integers(0, W), rng.integers(0, 300)
    if x < 700 and y > 110: continue
    b = rng.uniform(60, 200)
    art[y, x] += [b, b * 0.95, b]
# scanline texture, very faint
art *= (1 - 0.06 * (yy.astype(int) % 2))[..., None]
art = np.clip(art, 0, 255).astype(np.uint8)
q = Image.fromarray(art).quantize(256, dither=Image.Dither.FLOYDSTEINBERG)
pal = q.getpalette()[:768]; pal += [0] * (768 - len(pal))
bgpix = np.array(Image.fromarray(np.array(q)).convert("L"))  # placeholder, replaced below
idx = np.array(q)
bg = np.array(pal, np.uint8).reshape(256, 3)[idx]   # the background as the hardware shows it

# ---------------------------------------------------------------- the screen
C = dict(text=(232, 228, 220), dim=(138, 146, 156), sys=(176, 190, 200), head=(200, 206, 214),
         accent=(176, 44, 52), accent2=(96, 40, 48), help=(150, 156, 164), year=(212, 170, 120))
scr = bg.astype(np.int32).copy()
cells = {}  # (row, col) -> (ch, fg, bgmode)  bgmode: 'clear' | 'dim' | color

def panel(r0, r1, c0, c1):
    for r in range(r0, r1 + 1):
        for c in range(c0, c1 + 1):
            cells.setdefault((r, c), (" ", C["text"], "dim"))

def text(r, c, s, fg, bgm="dim", w=None):
    s = s if w is None else s.ljust(w)[:w]
    for i, ch in enumerate(s):
        cells[(r, c + i)] = (ch, fg, bgm)

# layout (rows 0-17, cols 0-63; row r at y 12 + 32r, col c at x 16c)
C["fixed"] = (110, 200, 235)   # Continue / Save states / Settings: blue, apart from the systems
C["rule"] = (70, 110, 140)
panel(4, 15, 1, 12)    # systems pane: ends a row above the hint line
panel(3, 15, 14, 44)   # games: up a row, level with the box art
panel(13, 15, 46, 62)  # details under the art
# systems scroll inside rows 4-10 (7 rows); the divider along the top of row 11;
# the fixed entries in rows 12-14, a row's gap above and below
for i, s in enumerate(["DOSPGA", "NES", "CoCo 2", "Arcade", "Atari 2600"]):
    if s == "NES": text(4 + i, 1, " " + s, C["text"], C["accent2"], 12)
    else: text(4 + i, 1, " " + s, C["sys"], "dim", 12)
text(11, 1, chr(0x100) * 12, C["rule"], "dim")   # a custom glyph: a line along the top of the cell
for i, s in enumerate(["Continue", "Save states", "Settings"]):
    text(12 + i, 1, " " + s, C["fixed"], "dim", 12)
games = ["1942", "Bases Loaded II", "Contra", "Days of Thunder", "Destination Earthstar",
         "Double Dragon II - The Revenge", "Double Dribble", "Dr. Mario", "Excitebike", "Fester's Quest",
         "Hogan's Alley", "Infiltrator", "Jaws"]
for i, g in enumerate(games):
    if g == "Contra": text(3 + i, 14, " " + g, (255, 255, 255), C["accent"], 31)
    else: text(3 + i, 14, " " + g, C["text"], "dim", 31)
title = "Nintendo Entertainment System"   # centered over the games and details (cols 14-62)
TITLE_X, TITLE_Y = (14 + (49 - len(title)) // 2) * CW, Y0 + 5   # a picture later: any pixel position
text(2, 14, "37 games", C["dim"], "clear")      # starts with the game list box
text(13, 46, " Contra", C["text"], "dim", 17)
text(14, 46, " 1988  Konami", C["year"], "dim", 17)
text(15, 46, " Shooter  1-2 pl", C["dim"], "dim", 17)
text(17, 1, " A play    B back    Left/Right column", C["help"], "clear")

def draw_cell(r, c, ch, fg, bgm):
    x0, y0 = c * CW, Y0 + r * CH
    blk = scr[y0:y0 + CH, x0:x0 + CW]
    if bgm == "dim": blk[:] = bg[y0:y0 + CH, x0:x0 + CW] >> 1
    elif bgm != "clear": blk[:] = bgm
    if ch == chr(0x100):
        blk[0:2, :] = fg
        return
    code = ord(ch) if ord(ch) < 256 else 63
    for fy in range(16):
        bits = FONT[code * 16 + fy]
        for fx in range(8):
            if bits & (0x80 >> fx): blk[fy * 2:fy * 2 + 2, fx * 2:fx * 2 + 2] = fg
for (r, c), (ch, fg, bgm) in cells.items(): draw_cell(r, c, ch, fg, bgm)

# box art at 1x (TLART: 512 header, palette at 256 (64 x RGBx), rows of 224)
a = open("CONTRA.ART", "rb").read()
aw, ah = a[8] | a[9] << 8, a[10] | a[11] << 8
apal = [tuple(a[256 + i * 4:256 + i * 4 + 3]) for i in range(64)]
ax, ay = 736 + (272 - aw) // 2, Y0 + 3 * CH
for y in range(ah):
    row = a[512 + y * 224:512 + y * 224 + aw]
    scr[ay + y, ax:ax + aw] = [apal[p & 63] for p in row]

# the logo (an image-slot picture later): a chunky "NES" from the font at 6x with a red-to-white ramp
S = 7
lx, ly = 16 + (192 - 24 * S) // 2, (140 - 16 * S) // 2
for k, ch in enumerate("NES"):
    for fy in range(16):
        bits = FONT[ord(ch) * 16 + fy]
        t = fy / 15
        col = np.array([255, 250 - 150 * t, 245 - 170 * t])
        for fx in range(8):
            if bits & (0x80 >> fx):
                x, y = lx + (k * 8 + fx) * S, ly + fy * S
                scr[y + 4:y + S + 4, x + 4:x + S + 4] = (scr[y + 4:y + S + 4, x + 4:x + S + 4] * 0.3).astype(np.int32)  # shadow
for k, ch in enumerate("NES"):
    for fy in range(16):
        bits = FONT[ord(ch) * 16 + fy]
        t = fy / 15
        col = [255, int(250 - 150 * t), int(245 - 170 * t)]
        for fx in range(8):
            if bits & (0x80 >> fx):
                x, y = lx + (k * 8 + fx) * S, ly + fy * S
                scr[y:y + S, x:x + S] = col
for i, ch in enumerate(title):
    for fy in range(16):
        bits = FONT[ord(ch) * 16 + fy]
        for fx in range(8):
            if bits & (0x80 >> fx):
                x, y = TITLE_X + i * 16 + fx * 2, TITLE_Y + fy * 2
                scr[y:y + 2, x:x + 2] = C["head"]

out = np.clip(scr, 0, 255).astype(np.uint8)
Image.fromarray(out).save("mockup.png")
# for the TV: the whole mockup as a background (256 colors)
mq = Image.fromarray(out).quantize(256, dither=Image.Dither.NONE)
mp = mq.getpalette()[:768]; mp += [0] * (768 - len(mp))
hdr = b"TLBG" + bytes([1, 0]) + struct.pack("<HH", W, H); hdr += bytes(512 - len(hdr))
open("MOCKUP.TLB", "wb").write(hdr + b"".join(bytes(mp[i * 3:i * 3 + 3]) + b"\0" for i in range(256)) + mq.tobytes())
print("mockup.png, MOCKUP.TLB")
