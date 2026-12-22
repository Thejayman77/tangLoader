# Loader appearance

The loader supports per-entry backgrounds, transparent logos and title images,
box art, save-state previews, and mixed text sizes.

## Editing from the web page

Open **Loader appearance** on the S3's page. Choose a system (one entry per
system) or Continue, Save states, or Settings, then Background, Logo, or Title
image. Return to the loader on the TV before reading or saving pictures.

- Choose a PNG, JPEG, or WebP, including an image made in ChatGPT. The browser
  scales and converts it; nothing is uploaded until **Save to loader**.
- Backgrounds fill 1024x600. **Fill** crops edges; **Fit** keeps the whole image
  with black borders. Horizontal/vertical sliders position the picture, and
  Brightness darkens it. The preview shows the converted picture, without the
  TV's text or darkened panels. Background conversion dithers gradients.
- Logos fit within 192x140; title pictures within 784x48. Transparent pixels
  stay transparent (alpha below 128); the hardware has no partial transparency.
  Neither is enlarged beyond its original size. Narrow images may gain a few
  transparent columns so sector padding fits the allocated SDRAM rows.
- **Load current picture** reads it from the card. A loaded background can be
  darkened again; for a different crop, choose the original image again.
- **Download backup** saves the exact displayed palette and pixels as a plain-text JSON
  backup (`.tangloader.txt`). Choose that file later to restore it (existing `.TLB` files can also
  be imported). The backup is a self-contained text download generated locally, without
  fetching it from the board again. Chrome may flag downloads initiated by
  the local HTTP page as insecure, even plain text; confirmation in Chrome
  remains a user action. Download before replacing/removing art you
  want to keep. Image input is limited to 32 MB and 64 million decoded pixels.
- **Save to loader** writes it into the default theme and triggers automatic
  reload. A full background may take about a minute to write to the SD card.
  Select that system on the TV to see it. **Remove from loader** restores the
  plain background or the text name. Switching entries warns about unsaved work.

No images are sent to an external service. This editor uses the existing fixed
layout and `THEMES/DEFAULT`; multiple selectable themes are not implemented.
The browser code is `main/web/appearance.js`; run `node tools/appearance_test.js`
for converter, crop, transparency, bounds, and full-screen tests.

## Files on the card

- **Where:** `0:/THEMES/DEFAULT/<entry>.TLB`, named after the entry as the
  home screen shows it: each system (`NES.TLB`, `Atari 2600.TLB`) and the
  fixed entries (`Continue.TLB`, `Save states.TLB`, `Settings.TLB`). An
  entry never shows another entry's picture. Characters FAT refuses
  (`/ \ : * ? " < > |`) become `_`.
- **Logos and titles:** `<entry> logo.TLB` (at most 192x140, centered in
  the logo area) and `<entry> title.TLB` (at most 784x48, centered over the
  game list and details, its middle at y 34 like the text titles), color 0 see-through. Without one, the
  menu draws the entry's name (logo area) or full name (title) as text.
- **Missing file:** that entry shows no picture: the plain menu, as before.
  A file that is not a 1024x600 version-1 background counts as missing.
- **Making one:** `tools/mkbg.py picture.png NES.TLB` (needs Pillow) scales a
  picture to 1024x600 and reduces it to 256 colors. `--demo light|dark`
  makes a placeholder. Logos: `--logo picture.png "NES logo.TLB"` (its
  transparency kept) or `--demo-logo NES ...`; titles: `--title "Nintendo
  Entertainment System" "NES title.TLB"` (tangLoader Console at 24x48, matching the text heading color, no shadow).
- **Copying one:** copy it onto the card, or use the web API:
  `curl -H "X-TangLoader: 1" -X POST --data-binary @NES.TLB "http://<board>/api/card/file?path=0:/THEMES/DEFAULT/NES.TLB"`
  (1 MB at most). Web uploads and deletions reload automatically. If you
  copy files onto the card outside the web API, use Settings: Refresh library.

Format: a 512-byte header (`TLBG`, version 1, width and height as 16-bit
little-endian, the rest zero), 256 palette entries of R, G, B, 0, then
1024 x 600 palette indices, row by row (615,936 bytes).

## How it is shown

- The menu core (`fabric/menu/tl_gfx.v`) keeps pictures in its 8 MB SDRAM,
  one SDRAM row per image line, and draws the chosen background under the
  text.
  A text cell with background color 0 shows the picture; color 8 shows it
  darkened (black when no picture is on); the border shows it as it is.
- The S3 (`main/bg.c`) never handles the pixels: the core's shell streams the
  file's sectors from the card into the SDRAM, 128 sectors (about 0.1 s) at
  a time, so keys are answered between chunks. One picture takes about 1 s.
- **The selected system's picture** shows at once if it is in the SDRAM.
  Otherwise the plain menu shows until it has loaded: loading starts once
  the keys have rested for 0.25 s, and moving on abandons it, so fast
  scrolling never builds a queue of old pictures.
- **Ahead of time:** after 1 s without keys, the other entries' pictures
  load too (up to 11), so moving between systems is instant afterwards.
- The SDRAM is not trusted after the FPGA is reloaded (a game), so the
  pictures load again on return; the text is usable meanwhile.
- The home screen darkens the systems column and the game list (color 8);
  the art column and the top line stay clear. Other screens (Settings
  pages, the card browser, choosers) are darkened all over.
- Console: `bg preview N:/path.TLB` shows that picture alone, with no menu
  text, until any key (for judging a full-screen mockup on the TV);
  `bg` lists what is loaded; `bg dim 0-3` sets how dark the panels
  are (0 = 1/2, 1 = 3/4, 2 = 1/4, 3 = 1/8 of the picture; default 0).

## Layout (approved 2026-12-03)

Drawn by `tools/mockup_home.py` (an NES screen with the real font, cell
grid, darkening and 256 colors; `bg preview` shows it on the TV). Rows are
the 2x grid (row r at y 12 + 32r, column c at x 16c). Navigation is
unchanged.

- **Logo:** a square area over the systems column (x 16-208, y 0-140), a
  picture (image slot, step 2).
- **Title:** the system's full name, centered over the game list and
  details together (columns 14-62), at y 17: a picture, so it is placed by
  the pixel. The game count ("37 games") in row 2, starting at the game
  list's left edge. The IP address and USB state move to Settings.
- **Systems pane:** columns 1-12, rows 4-15, darkened. Systems scroll in
  rows 4-10 (7 rows; the ^/v markers as today). A divider along the top of
  row 11 (a custom font glyph: a line on the cell's top edge). Continue,
  Save states and Settings in rows 12-14, in blue (apart from the
  systems), a row's gap above and below.
- **Game list:** columns 14-44, rows 3-15 (13 games), darkened; its top
  level with the box art's.
- **Box art:** at y 108 (row 3), centered in columns 46-62. Details pane
  (title, year and publisher, genre and players) in rows 13-15 under it.
- **Hint line:** row 17, plain text on the picture, no bar.
- **Colors:** off-white text, muted gray for secondary text, the system's
  accent (red for the NES) for the selected game (bright) and the selected
  system (dark), blue for the fixed entries. The text needs a palette the
  S3 sets (today's 16 VGA colors are fixed); the panels use dim 0 (1/2).
- **Art:** dark, quiet behind the panels, the interest in the header and
  the right side.

Built 2026-12-03 (items 1-3; the logo and title pictures wait for the image
slots): the text palette (menu_top.v, 0x2000C0, written by the S3 when the
menu core starts; menu.c s_tpal, indices keep their roles so other screens
follow), the divider glyph 0x01 (fabric/osd/font8x16.hex), and the layout
in home_render, in 2x rows and columns mapped to the small-text grid (each
2x row and column is two there, so the lists show twice as many lines).
Until the logo picture exists, the system's short name stands in the logo
area as text, and the title is text on row 0 (grid-aligned, not the 5 px
lower the picture will be).

## Pictures in the menu core (phase 2 step 4, 2026-12-03)

`fabric/menu/tl_gfx.v` replaced `tl_bg.v` and `tl_pics.v`: everything comes
from the SDRAM, nothing from block RAM but two line buffers and the slot
palettes (block RAM 18/46, was 46/46).

- **Images:** palette row R (256 entries R, G, B, 0), line j in row R + 1 + j
  (up to 1024 pixels). The S3 loads them straight from the card: palettes
  and whole 1024-wide lines raw (stream 0x800000 + byte), anything narrower
  through the image window (0x700000 + k, stride and base row at 0x200300).
- **Background:** under the text (0x200080), as before.
- **Slots:** eight, over the text, lower numbers in front (0x200200 + 16k):
  each an image at a pixel position (x a multiple of 4), stretched
  horizontally by a step (the 160-wide Atari previews over 256 pixels),
  optionally with color 0 see-through. The S3's use (`main/gfx.h`): 0 logo,
  1 title, 2 box art, 3 the save-state preview.
- **SDRAM map (rows of 1 KB, `main/gfx.h`):** backgrounds 8 x 608 from row
  16; box art 300 rows at 4880; the preview 256 rows at 5184; each entry's
  logo and title 12 x 216 rows from 5440.
- **Previews** are now shown at full resolution (256 x 240), not every
  other pixel and line doubled.
- **Limits the S3 keeps to:** slots never share a 4-pixel group on a line;
  x/4 + words <= 256; the words fetched on one line (256 for the
  background, a quarter of each slot's width) fit in a line (about 1300).
- Sim: `fabric/menu/sim/tb_gfx.v` (background + three slots, one through
  the window and stretched, one see-through, while another stream writes).

## Text sizes (mixed on one screen, 2026-12-04)

Besides the grid (8x16 cells, or 16x32 with large text), the menu core
draws up to 8 **text regions** over it, each in its own size
(`fabric/menu/tl_text.v`):

| Size  | Font                                  |
|-------|---------------------------------------|
| 8x16  | tangLoader Console, from Terminus (OFL-1.1, CP437) |
| 12x24 | tangLoader Console, from Terminus (OFL-1.1, ASCII; `tools/build_fonts.py`) |
| 16x32 | 8x16 at 2x                            |
| 24x48 | 12x24 at 2x                           |

A region is a pixel rectangle plus a size and the cell rows that hold its
text (rows 40-55, which the grid never shows); the S3 draws those rows with
`put()` like any other and writes the region's 12 bytes (0x200100 + 16k)
after them. Regions change nothing else: a screen that sets none looks as
before.

Home screen, as prototyped (main/menu.c `home_render`):

| Part | Large text | Small text |
|------|------------|------------|
| Title (no title picture) | 24x48, centered over the right side (smaller if it does not fit) | same |
| Logo (no logo picture)   | the name, 24x48 / 16x32 / 12x24, centered in the logo area | same |
| Game count  | 12x24 at x 224, y 80 | grid |
| Details     | 12x24, 22 x 4 cells over the pane (name, year and publisher, genre and players, file) | grid |
| Message, hints | 12x24, 84 columns, y 528 and 560 | grid |
| Systems, game list, fixed entries | grid (16x32) | grid (8x16) |

Checks: `fabric/menu/sim/tb_text.v` compares every pixel of two frames (both
grid sizes, five regions: every size, an overlap, a cut-off one, wrapping
columns, one off) with a model, on the source and on Gowin's synthesized
netlist (1,210,368 pixels, 87,232 in regions, none wrong).

## V2 menu startup and return

The menu FPGA boots with a short waiting message in text RAM. The normal
controller screen writes replace it. The 64-column default layout needs
neither the controller nor a mounted card to show the message.

While the controller discovers the current background, register 0x200082
bit 3 requests a dark blue gradient drawn without SDRAM. A real background
(bit 0) takes precedence. The selection updates on the frame boundary.
Missing artwork returns to the plain background and the screensaver still
turns it off. Older cores ignore bit 3. This covers the reload interval
without caching stale card contents or changing the timing of title and
logo text fallbacks.
