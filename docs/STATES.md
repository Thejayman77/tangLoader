# tangLoader save states

Four save slots per game plus an automatic one, from the in-game menu or the
web page. NES first; the core side is
`tangLoaderNES jsj/tl_nes/tl_nes_ss.sv`, the S3 side `main/state.c`. Other
cores use format 3 (below), built from a description the core publishes;
the Atari 2600 core is the first (tangLoaderAtari2600 `src/a26_machine.vhd`,
its docs/STATES.md section 11).

## Using them

- **Save state** (in-game menu): a two-row strip at the bottom of the screen,
  the game's picture above it, not dimmed. Left/Right pick slot 1-4 (each
  shows how long ago it was saved), A saves, B goes back. Saving over a used
  slot asks first.
- **Load state**: the same strip, with Auto and slots 1-4. It starts on the
  newest slot. The picture above shows the selected slot's screen. A loads
  and the game carries on from there at once; B goes back (the game's own
  screen is put back).
- **Save & exit** writes the resume point (slot "Auto") and returns to the loader.
- **Exit to loader** keeps the previous resume point. Both exits flush changed cartridge saves.
- In the TV library, select a game to choose **Play fresh** or one of its saved
  slots before loading. Games without saves start immediately. **Continue** on
  the loader home screen resumes the latest saved game.
- Every mapper in the core has save states (the licensed North American
  set): NROM/UxROM/CNROM/AxROM (0, 2, 3, 7), MMC1 (1), MMC3 and its boards
  (4, 47, 118, 119, 206), MMC2 (9), MMC5 (5), CPROM (13), BxROM (34), GxROM
  (66), FME-7 (69), NES-Event (105). "Save state (not this game)" would only
  show for a mapper the core does not have (such a game does not start).

- **Web page** (Save states card): the last launched game's slots with their
  age. Save (slots 1-4, asks before overwriting) and Load work while that
  game runs: the menu task pauses it as the in-game menu does (nothing shown),
  does the work and lets it go. Refused while the in-game menu or the
  Continue prompt is open. Download gives the slot's file (also after
  leaving the game). API: `GET /api/states`, `POST /api/states/N/save|load`,
  `GET /api/states/N/file`. Board (SMB3): save 2.0 s, load 0.4 s.

- **Save-state browser** (loader screen, "Save states" on the home screen, docs/LIBRARY.md):
  platform, then title, then that game's slots as a strip with the
  selected slot's picture; see "Save-state browser, platform / title /
  saves" below. The pictures go from the card straight into the menu core
  (fabric/menu/tl_pics.v keeps every other pixel and row: 128x120 shown at
  2x). The S3 remembers which STATES folders hold states (NVS "stdirs";
  every save adds its folder), so it does not walk the whole card (only
  once, while that list is empty).

Loading a state changes the game's battery RAM too; the next auto-save
writes that to the .SAV (as emulators do).

Timing on the board (SMB3): save 1.8-2.0 s, load 0.4 s, opening Load state
0.9 s (it keeps the game's screen to put back later).

## Files

`<ROM folder>/STATES/<ROM name>.S1` .. `.S4`, `.SA` (automatic), written as
`NAME.TMP` and renamed. Format 2: 181 sectors (92672 bytes), more for two
mappers, each part on a sector boundary:

| sectors | |
|---|---|
| 0 | header: "TLST", format 2, core state version (0xD03), chain bits, core_info (mapper flags), ROM size, time (unix s, 0 = clock not set), ROM name |
| 1 | state chain, bit 0 first (SS_BITS bits) |
| 2 | PPU RAMs: OAM 256, sprite temp 32, palette 32 |
| 3-4 | MMC5 expansion RAM (1 KB; zeros for other mappers) |
| 5-60 | SDRAM: CPU RAM 0x380000 (2 KB), VRAM 0x300000 (2 KB), cartridge RAM 0x3C0000 (8 KB), CHR RAM 0x200000 (8 KB), extra CHR RAM 0x3FE000 (8 KB) |
| 61-180 | preview: the screen, 256 x 240 palette indices |
| 181- | MMC5 only: cartridge RAM 0x3C2000-0x3CFFFF (56 KB, banks 1-7, 112 sectors); CPROM (13) only: CHR RAM 0x202000 (8 KB, 16 sectors); MMC1 SOROM only: the RAM chip without the battery, 0x3C2000 (8 KB, 16 sectors) |

Format 1 files (phase 1, 180 sectors) are not offered or loaded: the chain
grew with the other mappers, so they could not be loaded anyway.

A load is refused when the header's core version, chain length or core_info
differ from the running core (another core build, or another game).

Times come from the network clock (SNTP, pool.ntp.org, started when WiFi
connects). Slot ages are shown as "5 min ago", "yesterday", ...

## Format 3 (cores other than the NES)

The S3 picks the path by the running core: the NES (core id 0x02) gets
format 2 and everything above, unchanged; every other core must publish a
region descriptor, or it has no save states. A descriptor that cannot be
read or does not check out is never taken for the NES layout.

Core registers (same meanings as the NES where they overlap):

| reg | |
|---|---|
| 0xD00 | W [0] open/close; R [0] engaged, [1] this game can save, [2] signature OK, [3] invalid, [4] the last load committed |
| 0xD01-0xD02, 0xD03 | chain bits, engine version |
| 0xD08 | 1 save burst, 2 load burst, 3 commit; answers when done |
| 0xD0C-0xD0F, 0xD10, 0xD11 | identity: ROM CRC-32 (zlib, over the file's bytes), cartridge type, Superchip (core-specific bytes, compared as given) |
| 0xD20-0xD5F | descriptor: "TLSD", version 1, region count (1-5), total length (8 + 8 x count), then per region kind (1 chain, 2 register window), flags, core address (16 bits LE), length (32 bits LE) |

The S3 refuses a descriptor with another version, a count or length out of
range, an unknown kind, any flag set (none are defined), a region outside
0x0000-0xFFFF or over 0xD00-0xDFF, overlapping regions, not exactly one
chain region, a chain region whose length is not the chain bits rounded
up, or more than 181 sectors in all.

File: "TLST", format 3, one header sector, then the regions in descriptor
order, each from a sector boundary. The header starts as format 2's (magic,
format, engine version, chain bits, then `info` = ROM CRC-32, `rom_size` =
the media length the core reports at 0xB04, time, ROM name), then core id,
cartridge type, Superchip, region count, a CRC-32 (zlib) over every
region's bytes in table order, and the region table as saved (kind, flags,
address, length, first sector). Atari 2600: chain 136 bytes
at 0x1000, RAMs 2176 bytes at 0x2000: 7 sectors (3.5 KB).

- Save: refused while the core reports invalid (so a failed load is never
  written as Auto); session, save burst, signature checked, every region
  read, close; NAME.TMP written whole and renamed.
- Load: the file read and checked before the core is touched: format, core
  id, engine version, chain bits, ROM CRC-32, ROM length, type, Superchip,
  the region table (flags included) against the running core's
  descriptor, the file long enough, and the regions' checksum (a damaged
  file is refused, not loaded). Then: windows and chain buffer written and each read back and
  compared, load burst (signature checked), save burst and the chain
  compared with the file, commit (status must say committed, not invalid).
  From the first write on, a failure leaves the core holding the game until
  a good load or a relaunch; the message says so.
- Which path: the running core's id, read from its shell inside the same
  card session as the save, load or preview (not the last launch, so it is
  right after a reboot or a core loaded another way). If it cannot be read
  the operation stops with that reason; nothing falls back to a cached id.
- Slots: a slot is used if its file is a state, format 2 at full size or a
  plausible format 3 (regions in order, file long enough), whatever is
  running; whether it fits the running core is the load's check. So the web
  page lists a ROM's slots before any game has been launched.
- Browser: files from 2 sectors up; format 3 shows no picture yet. The
  header names the hardware core (shell core id); stored cores are kept in
  slots with their own numbers, so the S3 remembers which hardware id each
  stored core reported when it last ran (NVS "hwids", with the core image's
  CRC, so a replaced core does not inherit it), noted only after a launch
  that loaded the core, launched the file and read this launch's id. When exactly one stored
  core that opens the file is known to be that hardware core, it launches
  without asking (TV browser and web play); otherwise the chooser, as
  before.
- In-game Load state keeps the game's own screen (no previews yet).
- `state verify N` works the same (files compared after the header).
- Previews (descriptor version 2; the core's side: tangLoaderAtari2600
  docs/STATES.md section 12). A core describes its picture (kind 3: read
  window, width up to 256, maximum rows up to 240, stream address, index
  bits up to 7) and its palette (kind 4: 4 bytes per color, R, G, B, 0).
  Nothing in the S3 or the menu core is specific to a core.
  - Save: the picture acquired, its palette read, released. File (header
    version 2): a preview block (width, rows, bits, the palette's and the
    pixels' sectors, a CRC-32 over the block and the palette) after the
    machine regions: palette sector, then pixels. Header, machine regions
    and palette through FatFs, the pixel sectors straight from the core to
    the card, so the S3 never holds them and does not sum them: a damaged
    picture is shown as it is (the thumbnail only; the machine state keeps
    its own checksum, and a damaged state is still refused). Header
    version 1 (saves before 2026-11-30) also summed the pixels; both read
    the same (the browser and Load state check the block, not the sum). A
    failed capture saves without a picture.
  - In-game Load state: as the NES, the picture streams straight from the
    card into the core's spare buffer after the header's preview block is
    checked; a slot with no picture (or a byte that did not land) is black.
    The screen goes black at once on a slot change (the next picture
    replaces the game's frame, not the last picture). Back releases; a
    load's commit releases too.
  - Browser: the menu core draws a picture in the file's own format and
    palette (docs/ROMINFO.md, "Menu core"): the S3 writes the picture
    slot's width, scale, rows and palette mode, then streams the palette
    sector and the pixels straight from the card, as it does NES pictures.
  - Board (2026-11-29): Atari save 2.0 s, load 0.6 s, a slot change in
    Load state about 0.3 s, a browser page of four Atari pictures 0.92 s
    (four NES pictures: the same).
  - Board (2026-11-30, the sector cache and header version 2): Atari save
    1.05 s (core 0.05 s, card 1.0 s), load 0.6 s, `state verify` PASS.
- Board (Atari 2600, 2026-11-28, before previews): save about 1.0 s (core 37 ms), load
  0.6 s; `state verify` PASS on 2K, 4K and 8K (F8) cartridges; Auto on Exit
  and Continue work; the browser launches an Atari state in the Atari core
  after an S3 restart. NES (format 2) verify unchanged.
- The hardware-free part (descriptor checks, header, the load's checks) is
  main/state3.c, tested on the host: `cc -std=c11 -Wall -Wextra
  -fsanitize=address,undefined -I main tools/state3_test.c main/state3.c main/statepv.c`
  (good files and descriptors accepted; damaged payload, flags, identity,
  region table, truncation and malformed descriptors refused; the path for
  each core id and for no id; nothing noted after a failed core load or
  launch).

## How the core does it (tl_nes_ss.sv)

The console is paused by the in-game menu (nes_video holds it at the end of
scanline 3, nes.v stalls every clock enable between cycles). The S3 then
opens a state session (register 0xD00 = 1); the core engages once the NES has
been held for 16 clocks (status bit 0).

- **State chain.** Every NES state register is on one shift chain: each
  clocked block in the CPU (T65), DMA, APU (all channels and the frame
  counter), PPU (clock, scroll, background and sprite pipelines, registers),
  the phase 1 mappers and the board top's joypad latches has an `ss_en`
  branch that shifts its registers one place (`ss_i` -> ... -> `ss_o`).
  Between shifts parts of the console still clock (bus-hold latch, joypads,
  APU edge detectors), so the chain only ever moves in one unbroken burst of
  SS_BITS clocks: "save" (0xD08 = 1) rotates it (it closes on itself, so the
  console is left as it was) copying every bit to a 256-byte buffer (LUT RAM)
  the S3 reads at 0x1000; "load" (0xD08 = 2) shifts the buffer in. A 16-bit
  signature register sits in the chain; status bit 2 says it holds 0xC35A,
  which after a full burst proves the chain length matched the build.
- **PPU RAMs** (OAM, sprite temp, palette) through a port at 0x1400-0x153F,
  and the **MMC5 expansion RAM** (1 KB, block RAM in the mapper) through the
  same port at 0x1800-0x1BFF (core state version 2). While a session is on
  the MMC5's own writes to it are held off and its read port is the
  session's; its read latch is left out of the chain (it settles again from
  the restored address one clock after the session).
- **MMC5 sound unit** (a second APU, snd_mmc5): not in the chain. A North
  American NES does not mix cartridge sound, so only its length-counter
  status read ($5015) could differ right after a load; chaining it would
  keep its whole sound path in the fabric (~1.5 LUT per register).
- **SDRAM** through port B of sdram_nes: reads via the window 0x2000-0x3FFF
  (base 0xD04-0xD06), writes via the window or the shell's byte stream with
  stream address bits [22:21] = 11 (SDRAM address {1, addr[20:0]}). Cartridge
  RAM writes also update the battery-save mirror and count as game writes.
- **Frame buffer** (previews): rows N, N+1 at 0x4000-0x41FF (row 0xD09);
  written by the stream with bits [22:20] = 101 (pixel addr[15:0]).
- While a session is on, the NES's own SDRAM requests are held off and its
  video, audio and battery-mirror writes are held still. At the end the
  SDRAM controller's two read latches are put back from the chain (they hold
  data the CPU/PPU have fetched but not yet used) and its request edge
  detectors resynchronised (`ss_sync`), so the console resumes exactly.

Chain length: 1806 bits with every mapper (1317 in phase 1;
`jsj/tl_nes/ss_bits.vh`, measured by the sim, see below). The chain runs
through all the mappers whatever the game (a disabled mapper's registers just
ride along), so the length is the same for every game. Register map: the header comment of tl_nes_ss.sv.

Stream address map (shell byte stream, docs/SHELL.md): [23] OSD text;
[22:20] = 100 battery-save restore (0x400000 + n); 101 frame buffer; 11x
save-state SDRAM; else the ROM loader.

### Cost (Gowin, tangLoaderNES build_ss 2026-11-24)

Logic 62% -> 73%, CLS 82% -> 86%, registers 38% -> 41%, BSRAM 41/46 (no new
block RAM; the frame buffer's NES-side port became read/write). NES clock
Fmax 28.0 MHz for 21.6 (29% margin), fclk 102 MHz for 64.8, video 82 for 57.6.
Then (same day) the core dropped the non-North-American boards: logic 59%,
CLS 72%. Phase 2 (every mapper in the chain, MMC5 ExRAM port): logic 61%,
CLS 72%, registers 30%, BSRAM 39/46; NES clock Fmax 35.4 MHz for 21.6, fclk
85 for 64.8, video 82 for 57.6.

## How the S3 does it (main/state.c)

- Card reads go through a sector cache for the card session (main/sd.c,
  256 sectors in PSRAM, cleared at every card init): FatFs reads the same
  directory and FAT sectors for each mkdir, open, unlink and rename, and
  every read crosses JTAG (about 8.5 ms). Writes through FatFs update it;
  a sector written straight from the core (`sd_write_buf`) is dropped from
  it. A write's read-back still reads the card.

- Save: session open, chain burst + small parts (chain, PPU, MMC5 RAM for
  mapper 5) read into
  PSRAM and written through FatFs (header and those, verified), the file
  extended to full size, then every other sector goes straight from the core
  to the card: CREG_BLKRD fills the shell's buffer from the core registers and
  SD_WRBLK writes it (`sd_write_buf`, no copy through the S3, no read-back).
- Load: header checked, chain, PPU (and MMC5 RAM) written through the
  register port, the SDRAM parts, the preview and a mapper's extra RAM
  streamed from the card into the core
  (SD_RDBLK to the core stream, by the file's cluster map).
- Previews in Load state: the paused screen is kept in PSRAM on entry
  (0.9 s) and put back when leaving without loading.
- The in-game menu does its card work outside the menu task's session
  (`OSD_WORK` -> `osd_work`); the game stays paused meanwhile.

Console: `state [info|save N|load N|verify N]` (0 = auto). `verify N` loads
N, saves to slot 4 with the game still held and compares the whole files:
equal in every sector after the header means the load restored the state
exactly (board, SMB3, 2026-11-24: PASS). `osdkey KEY...` presses in-game menu
keys (open up down left right a b start) for testing without a pad.

## Simulation (tangLoaderNES jsj/sim_ss)

Verilator: GameLoader + NES + SDRAM model + tl_nes_ss, the same glue as the
board top, driven like the S3 does (register port and stream).

- `jsj/sim_ss/run.sh` builds `obj/Vtb_ss`.
- `obj/Vtb_ss ROM 30 --measure` prints the chain length; put it (plus 32)
  in `jsj/tl_nes/ss_bits.vh` after any change to a chained module.
- `jsj/sim_ss/sstest.sh ROM A M SEED`: save at a random clock in frame A,
  play M frames, play on, load, play the M frames again: every frame's
  picture and sound must match, and a run with no save must match too.
  2026-11-24: Excitebike, Zelda, Metroid, Mega Man 2, Tetris, SMB3, Super C,
  Contra, King's Knight, Wizards & Warriors: all PASS (mappers 0/1/2/3/4/7);
  phase 2: Punch-Out (9), Super Mario Bros./Duck Hunt (66), and test ROMs
  for the mappers with no game at hand: all PASS.
- `jsj/sim_ss/testroms/mkroms.py OUT` builds those test ROMs (its own small
  6502 assembler, asm6502.py): MMC5, CPROM, BxROM, FME-7, NES-Event. Each
  switches banks every frame and by IRQ mid-frame where the board has one,
  writes its RAMs (MMC5: ExRAM, split screen, fill mode, multiplier, RAM
  banks), scrolls, moves sprites and plays notes, so a missed register
  changes the frames after a load. Check that the test can fail: with the
  MMC5 RAM restore left out of the sim it reports FAIL.
- `OBJ=dir jsj/sim_ss/run.sh` builds elsewhere and `VTB=dir/Vtb_ss
  sstest.sh ...` runs that build (to test while another run is going).

## Save-state browser, platform / title / saves (2026-11-29)

Loader menu ("Save states" on the home screen) and the web page's save-states
card show the same groups.

**TV:**

1. Platforms with saves and how many games each. A platform is the core
   that made the state: the header's core id (format 2 is the NES), named
   as the stored core noted as that hardware core ("Unknown" if none).
2. Titles: that platform's games by their clean name from the ROM folder's
   INFO/INDEX.TXT (the ROM file name where there is none); two ROM files
   with one title show the file name after it. Left/Right switch between
   A-Z and most recently saved first; the choice is kept (NVS "brsort").
3. Saves: Auto and slots 1-4 as a strip under the selected slot's picture
   (256x240, centered, picture slot 0 of tl_pics), with its age; an empty
   slot shows nothing. It opens on the newest save. A plays it (the core
   that made it, the ROM, the state); B goes back a level, keeping the
   selection there.

**Web page:** the same three levels as lists with links (Save states >
platform > game), a sort button (kept in the browser's localStorage),
Running game (the last launched game's slots) and Refresh list. The slots
have Save, Load, Play and Download as before.
`GET /api/states/index[?refresh=1]` gives the platforms and games (key = the
full ROM path).

**ROM library card:** a folder picker filled from `GET /api/card/folders`:
the folders (both partitions, four levels deep, STATES and INFO skipped)
holding files a stored core opens by file type, plus "New folder under ROMS"
for uploads. The S3 walks once and keeps the list until the ↻ button, a ROM
upload or a change to the cores' file types.

**Underneath (state.c, index):** a game is (ROM folder, file stem), never a
title. Built from the STATES folders the S3 already knows (the NVS list;
one whole-card walk if none), each slot's header checked by the rule Load
state uses (a format-2 file at full size or a plausible format 3, its time
from the header). Kept across browsing and web requests; a save drops it
and the next look rebuilds it (about 2-4 s for 10 games), or refresh=1.
The menu task and the web server each take a copy under a lock. No limit on
the number of games.

## Later

- Faster saves (measured 2026-11-30, Atari save 1.05 s): the card part is
  now about 0.3 s of FatFs block writes (18; each crosses JTAG twice and
  is read back from the card), 0.3 s for the 75 picture sectors (one CMD24
  each), and 0.3 s of directory work (mkdir, open, unlink, rename).
  Multi-block writes (CMD25, a shell change in every core) would save
  about 0.1 s of that.
- Battery saves keep 8 KB of cartridge RAM (the .SAV mirror). MMC5 boards
  with 16-32 KB of battery RAM (some Koei games) would lose the rest between
  power-ups; save states do keep it all (the extra sectors above).
