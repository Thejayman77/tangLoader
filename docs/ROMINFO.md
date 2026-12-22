# ROM info and box art

The menu shows a ROM folder like a frontend: clean game names (sorted by
them) on the left and, for the selected game, its box art and details on the
right. The web page fills the info in.

## On the card

Next to the ROMs, in a folder named `INFO` (hidden in the menu):

- `INFO/INDEX.TXT`: one line per ROM, tab separated, `#` lines ignored:
  `file  crc  name  year  publisher  developer  genre  players  art  match`.
  `crc` is the ROM's CRC-32 without its 16-byte iNES header (the one No-Intro
  lists as `.unh`; dumps with a different header still match). `art` is 1
  when `<rom>.ART` exists. `match` is the No-Intro title it came from.
  ASCII only (the web page strips accents).
- `INFO/<rom without extension>.ART`: box art. Sector 0 is the header:
  `"TLART\0"`, version 2, pad, width (u16 LE, 1-224), height (u16 LE, 1-292),
  and at byte 256 the 64-color palette as R, G, B, 0. From byte 512 one
  palette index per pixel, rows of 224 bytes (only `width` used), padded to a
  whole sector: the menu core's memory layout, so the S3 streams the file
  from the card into the core without touching the pixels. Shown at 1x.
  (Version 1, 2026-11-26 morning: 160 rows of 256 drawn at 2x, too soft; the
  menu refuses it and says to refresh.)
- `INFO/<rom without extension>.THM`: a 58 x 80 PNG of the art for the web
  page's list. The menu ignores it.

The web page sizes art to fit 224 x 292 (a box comes out about 205 x 292).

## Menu (main/menu.c, main/rominfo.c)

- Opening a folder reads `INFO/INDEX.TXT` too (one more card session). With
  at least one named entry the folder is shown split: names in the left half,
  the art centred in the right half from list row 2, and the details in the
  rows under the 292-pixel art area (2x text: year + publisher, genre,
  players, file name; 1x text adds the full name and the developer).
- Art loads when the cursor has rested 150 ms and Up/Down (pad) or S1 is not
  held (about 0.26 s per box, card to core). Moving the cursor turns the art off first, so a name never shows
  with another game's box.
- An index write increments `rominfo_gen` and prompts the TV to reload
  the library or current folder, keeping the selected file. Bulk uploads
  mark INFO artwork and thumbnails with `staged=1` to defer that refresh
  to the index write. Manual uploads still notify the menu immediately.
- `GET /api/menu` reports the last art load in `art`.
- Whenever the menu (re)starts on a menu core, it turns the pictures and the
  art off first: an S3 restart leaves the core running with them on.

## Menu core (fabric/menu/tl_pics.v)

Box art shares the save-state pictures' 64K x 7-bit memory (never on
together): pixel x,y at `y * 224 + x`, stream address `0x300000 + y*224 + x`.
The row base (`(y<<8) - (y<<5)`) is registered, as vc only changes at the
start of a line. Registers 0x200020-26 (x, y, enable, width, height[8:0]) and
a 64-entry palette at 0x200100 + i*4 (distributed RAM). Drawn at 1x.

Save-state pictures (four slots, 128 x 120 each, drawn at 2x) come in two
forms:
- NES pictures as always: 256 x 240 NES palette indices at
  `0x100000 | n<<16 | y<<8 | x`, every other row and column kept.
- Any core's own picture (docs/STATES.md "Format 3"): the slot's format at
  0x200040 + n*4 (width, scale, rows, palette mode), its palette (128
  entries, block RAM) at `0x210000 | n<<9 | i<<2 | c`, the pixels in order
  at `0x400000 | n<<16 | k`; every other row kept, each row scaled to 128
  columns, rows past the picture's height black.
The pipeline is three clocks (address, picture memory, palette); menu_top
gives it the next pixel's coordinates from a second counter one pixel
ahead, so it lines up with the text. Cost (2026-11-29): BSRAM 45/46, logic
21%, pclk Fmax 63.8 MHz for 57.6. Sim: fabric/menu/sim/tb_pics.v (an NES
picture, a 160-wide own-palette picture with 200 rows, box art; every
pixel) PASS.

## Web page (ROM library card)

- Open lists the folder's files that a stored core opens (its file types,
  docs/CORE_PROTOCOL.md section 7) with their info. The databases and box
  art are those of the system set on that core (`db`, e.g. "Atari - 2600");
  without one the page says so and cannot fill.
- Auto-fill missing, per ROM without a name: `GET /api/card/crc` (the S3
  reads the ROM from the card: ~6.5 s for 384 KB, once; stored in the index),
  the title from No-Intro by that checksum, year/publisher/developer/genre/
  players from libretro-database `metadat/*` by title (fields a title lacks
  come from the same game's other entries, USA first; "R&D?" becomes
  "R&D"), box art from
  libretro-thumbnails `Named_Boxarts` (the title, then without extra tags,
  then plain "(USA)"), matched without regard to capitals against the
  folder's file list (two GitHub API calls per page load, 60 an hour allowed
  unsigned; exact names only if that fails): libretro's
  "WWF Wrestlemania (USA)" for No-Intro's "WrestleMania". The browser fetches these from raw.githubusercontent.com
  (CORS open), shrinks the art (stepwise halving), reduces it to 64 colors
  (median cut + 4 k-means passes) and writes `.ART` and `INDEX.TXT` through
  `POST /api/card/file`. Auto-fill and Refresh save the index every eight
  pending entries and at completion. Stop finishes the current game and
  saves the remaining entries. A row error also triggers a save attempt
  for completed entries. Closing the page abruptly or losing connectivity
  can leave uploaded art without its latest index entry. Reopen the folder
  to see what reached the card. Manual edits still save individually.
- Systems libretro has no databases for (the page's `RI_MAME` table): the
  checksums and details come from a MAME software list (CC0-1.0) and the
  box art from a thumbnail repo in libretro's layout. CoCo, "Tandy - TRS-80
  Color Computer": MAME's `hash/coco_cart.xml` (112 carts, each a single
  ROM, so the CRC is the whole `.ccc` file's; title, year, publisher,
  developer; no genre or players) and WizzardSK/Tandy_-_TRS-80_Color_Computer.
  That set names its art "Title (Year)" with its own spellings and years
  ("Downland v1.1 (1984)" for MAME's "Downland (v1.1)", 1983), so art is
  matched by title alone, ignoring case and punctuation: the title with its
  version, then without. 58 of its 64 boxes match (2026-12-01); the rest
  differ in name (its "Galatic Attack", MAME's "Cyrus World Class Chess"
  for "Cyrus Chess"): set by hand. The tested Downland v1.1 and Daggorath
  `.ccc` files match MAME by CRC.
- Refresh all: every matched ROM's art again (and its .THM), empty details
  filled; names and edited fields kept. About 4.4 s per ROM.
- Open shows each ROM's .THM in the list (fetched one at a time).
- Edit opens in a row under the game. Name and fields by hand, a No-Intro title search (sets the fields and
  fetches its art), your own image, or no art. The preview is drawn as the TV
  shows it (64 colors, 2x).
- Card file calls are refused while a game runs (they hold the JTAG lines).
  Writes go only into a folder named INFO.

Board, 2026-11-26: auto-fill of 37 user-supplied ROMs from the page; 36 matched.
Bases Loaded II (MMC1, 256 KB PRG + 128 KB CHR, headerless CRC 04C4ADFE) is
not in libretro's No-Intro copy (B9CF171F there): set by hand. Version 2 art:
205 x 292, 259 ms to the core.

Data gaps are libretro's: e.g. no year for Hogan's Alley, Wild Gunman,
1942 or Mike Tyson's Punch-Out!! under any entry.

## V2 Auto-fill verification

Run `node tools/rominfo_batch_test.js` and `python3 tools/rominfo_card_test.py`.
The synthetic 1,000-ROM test with art produced 125 index writes and
2,125 file uploads overall, down from 1,000 and 3,000 respectively.
These counts do not measure TV input latency. A single ROM checksum
still holds the card session for the full read.

On V1, use a disposable folder with at least ten matchable ROMs lacking metadata. Compare
the same initial folder and web requests before and after the S3 update.
Record elapsed time, the longest delay moving through the TV menu, and
web response times during checksums and index saves. Stop during the
second batch, reopen the folder and verify completed names, thumbnails
and TV selection. Check that Refresh preserves a manual name. Use a
freshly reloaded web page after the update.
