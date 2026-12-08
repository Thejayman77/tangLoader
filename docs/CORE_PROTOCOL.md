# Writing a core for tangLoader

How a core joins the tangLoader platform (Tang Nano 20K + ESP32-S3). Each core
lives in its own repo (tangLoaderNES is the worked example). It pulls the
platform blocks from this repo's `fabric/` at build time. The loader side
(menu, S3 firmware, web page) stays in this repo. Read this first, then the
per-block docs it points to.

Status 2026-12-06: NES, Atari 2600, CoCo 2, DOSPGA and tangCade have
platform integrations. Features and save-state support vary by core; use
the matching core documentation and release manifest. File types per core
and the load contract are described below.

## The split

| | lives in | owns |
|---|---|---|
| Core repo | e.g. `../tangLoaderNES` | the machine, its video/audio timing, its media format, the core's register map |
| tangLoader `fabric/` | this repo | the shell, USB input, hotkeys, in-game menu window, audio out, save mirror, DVI out, font |
| tangLoader firmware | `main/` | card, filesystem, menus, saves/states files, web page, loading cores |

A core never copies `fabric/` files. Its build script takes a tangLoader
checkout (`TANGLOADER=dir`, default `../tangLoader`) and adds the files from
there, so a platform fix reaches every core on its next build (see
tangLoaderNES `jsj/tl_nes/run.sh` and `tl_nes.tcl`).

If a core needs a platform change (a new shell op, a new block), make it here,
in `fabric/` and `docs/`. Don't patch a copy in the core repo.

## Board pins (same in every core)

| signal | pin | |
|---|---|---|
| clk_27 | 4 | 27 MHz crystal |
| key_s1 / key_s2 | 88 / 87 | pressed = high |
| tmds clk, d0, d1, d2 | 33/34, 35/36, 37/38, 39/40 | DVI out (`fabric/video/gw_dvi_tx.v`) |
| sd_clk, sd_cmd, sd_dat0, sd_dat3 | 83, 82, 84, 81 | SPI mode; the shell drives them |
| usb_dp / usb_dn | 27 / 28 | USB host (`fabric/usb`) |
| i2s_bclk, i2s_lrclk, i2s_din | 56, 55, 54 | MAX98357A (`fabric/audio`) |
| pa_en | 51 | onboard amp enable: keep it off |
| led[5:0] | 15-20 | active low |
| tck/tms/tdi_pad_i, tdo_pad_o | (none) | GW_JTAG ports: top-level names exactly these, no .cst entries |

The JTAG lines are shared with the Nano's BL616. The S3 drives them only while
it is attached and releases them afterwards. Nothing in a core changes that.

Video: 1024x600 at 60 Hz, 57.6 MHz pixel clock (27 x 32 / 3 = 288 MHz serial,
/5), the same as the menu core. Keep that mode so the TV never re-syncs
between the menu and a game. A machine with its own frame rate holds its
clock to fit a fixed-length frame. Don't vary the frame length (docs/OSD.md,
"NES pause without losing the monitor's sync": the test monitor blanks on that).

## 1. The shell (required)

Instantiate `fabric/shell/tl_shell.v` (with `tl_stream_cdc.v`), contract in
docs/SHELL.md:

    tl_shell #(.CORE_ID(8'hNN), .FILT(4), .CLK_KHZ(<shell clock in kHz>)) shell (...)

- **CORE_ID**: one byte, unique, recorded in the table in docs/SHELL.md.
  0x01 menu, 0x02 NES, 0xF0 shell test. Reserved next: 0x03 Atari 2600,
  0x04 CoCo 2. Register a new id there before the first build. The S3 keys
  per-core settings on it (picture options, turbo).
- **Shell clock**: the core's main clock, at least 16x the JTAG TCK the S3
  uses. The S3 reads it with CLKINFO and adapts. NES runs it at 64.8 MHz.
- **core_ctrl[23:0]** (from the S3): bit 0 = hold the machine in reset while
  media streams in, bit 1 = pause, bit 2 = the in-game menu is shown. Other
  bits are the core's own.
- **core_status[15:0]** (to the S3): bit 0 = media loaded OK, bit 1 = load
  error. The S3 checks bit 0 after streaming a file (`card_launch`
  status_ok_mask 0x1). Bits 2-15 are the core's own, documented in its top
  file. NES: [2] running, [3] loading, [4] "this game's mapper is in the
  core". When a file can't run, report it in a status bit and have the S3 say
  so in plain words, as NES does for mappers.
- **core_info[31:0]**: free. Shows up in the menu task's status reads.
- **menu_req**: from the hotkey block (below).
- **Core register port** (creg_req/we/addr/wdata/ack/rdata): every block below
  hangs off it at a fixed address. A register that answers nothing returns an
  error to the S3, which is how the S3 tells whether a core has a feature.

### The register map every core uses

| addr | block | needed |
|---|---|---|
| 0x000-0x7FF | USB input (`fabric/usb`, docs/USB.md) | yes (no other input) |
| 0x800-0x801 | master volume (`fabric/audio`, docs/AUDIO.md) | if it makes sound |
| 0x900-0x901 | in-game menu window (`fabric/osd`, docs/OSD.md) | yes |
| 0xA00-0xA02, 0x8000-0x9FFF | battery-save mirror (`fabric/save`, docs/SAVES.md) | if it has battery RAM |
| 0xB00 | picture options: [0] fill 4:3, [1] sharp, [2] stretch, [3] hide overscan | optional; the in-game menu shows Picture/Scaling/Overscan only if present |
| 0xB01 | turbo rate 0-3 | optional (Controllers screen) |
| 0xB02 | cart options, written at launch | core-specific (NES: SOROM/EWROM) |
| 0xB04-0xB07 | media length: the file's exact size in bytes, little-endian, written by the S3 before the first stream byte; reads back what was written | yes for media whose length matters (headerless ROMs); see "Loading a file" |
| 0xC00-0xCFF | debug log | optional |
| 0xD00-0xD09, 0x1000-0x41FF | save-state engine (docs/STATES.md) | optional |
| 0xB20-0xB3F | the core's message when it cannot run a file (read-only, NUL-terminated) | optional |
| 0xE00-0xECF | the core's own in-game menu options (`fabric/coreopt`, "Core options" below) | optional |
| 0xF00-0xFBF | system-ROM descriptor (read-only; "System ROMs" below) | only for a core that needs system ROMs |

Keep the meanings. If a core's 0xB00 bits mean something different, the S3
will apply the wrong saved setting. Put new core-specific registers in a free
range and document them in the core's top file.

### The stream address space (rom_addr[23:0])

The shell writes bytes into the core at an auto-incrementing address (SD
sectors straight from the card, or buffer bytes from the S3). Fixed so far:

| range | use |
|---|---|
| 0x000000 up | the media file, from offset 0, in order (`card_launch`) |
| 0x200000-0x3FFFFF | system ROMs, each at the address its descriptor line gives ("System ROMs"); reserved in every core |
| 0x400000 + n | battery-save restore (bit 22), before the core is released |
| 0x500000, 0x600000 | NES save-state frame buffer / SDRAM areas |
| 0x800000 + n | the in-game menu's text cells (bit 23): route these to `tl_osd` |

A core maps the rest as it likes. SDRAM is not refreshed while the FPGA
reconfigures, so the core loads its own media from the card after each
launch. Nothing survives from the menu core.

### Loading a file (the S3's sequence, `card_launch` in main/cardfs.c)

1. The S3 loads the core into the FPGA and reads STATUS (the core id picks
   the per-core rules below).
2. CORE_CTRL bit 0 = 1: the machine is held in reset.
   - For a core with system ROMs ("System ROMs" below), each ROM file is
     then streamed whole to its address. The S3 checked each one's size
     before this step; a ROM that can't be streamed stops the launch with
     the core held.
3. The file's exact length goes to 0xB04-0xB07. With no file (a core with
   system ROMs started on its own, e.g. CoCo BASIC) the length is 0 and no
   file is streamed. The S3 first reads 0xB04:
   no answer = a core without the register (NES), skipped. A core that
   answers must take all four writes (auto-increment, LSB first) and read
   them back the same, or the load stops here with the core still held.
   A core that needs the length clears it when core_ctrl[0] rises and, if
   none was written by the release, reports bit 1 (can't run). That covers
   a lost probe read, which looks like "no register" to the S3.
4. The file is streamed from address 0x000000 in whole 512-byte sectors, in
   order. Bytes from the length up to the end of the last sector are
   padding: a core that sizes or scans the media uses the length, not the
   byte count.
5. Per-core settings while still held: battery-save restore (0x400000),
   cart options (0xB02), master volume (0x800), the core's own options
   (0xEC0+, with this ROM's per-game ones; "Core options" below).
6. CORE_CTRL = 0: release, only if every step above worked (a failed load
   leaves the core held, so it never runs a partial file). Everything the
   core decides about the file (detected type, options, "can't run this")
   is final at this edge. The machine starts from reset here.
7. 20 ms later the S3 reads core_status: bit 0 = the file is loaded and
   running, bit 1 = the core cannot run it. Bit 1 wins over bit 0. Anything
   but "bit 0 and not bit 1" sends the menu core back with the reason. With
   bit 1 the S3 first reads the core's own message from 0xB20-0xB3F (up to
   31 printable ASCII characters, NUL-terminated; anything else, or no
   answer, gives the generic "the core cannot run this file"), before the
   menu core replaces it. The menu then shows the failed-launch screen:
   the reason, Game options (when the core has per-game options), Retry,
   Back. The NES, which has no message registers, keeps its mapper message
   in main/menu.c.

Reset game repeats 2-7 with the same core and the same file, or with no
file for a core with system ROMs that was started without one. A core
without system ROMs that was started without a file (DOSPGA) is reset
instead: CORE_CTRL bit 0 for 20 ms.

### System ROMs (cores that need them, e.g. the CoCo 2's BASIC)

A core that needs ROM images at every launch describes them; nothing about
the machine is coded in the S3.

- **Descriptor:** core registers 0xF00-0xFBF, read-only text, at most 192
  bytes: `SR1\n`, then one line per ROM, `path=size@address\n`.
  - The path is from the root of a card volume, inside a folder, no volume
    prefix. Size is decimal, the file's exact size. The stream address is
    hex, inside 0x200000-0x3FFFFF.
  - CoCo 2: `SR1\nROMS/COCO2/SYSTEM/BAS12.ROM=8192@200000\nROMS/COCO2/SYSTEM/EXTBAS11.ROM=8192@210000\n`
  - No answer at 0xF00 (or text not starting with `SR1`): no system ROMs,
    and the launch is the plain one above. A core whose descriptor is
    broken that way must still refuse to run without its ROMs.
  - A line that breaks the format stops the launch ("The core's
    system-ROM list is broken"). A system ROM can't be left out.
- **Volume:** the file's volume; with no file, the first volume that has
  the first ROM's folder.
- **Kept:** the S3 keeps each stored core's descriptor from its last launch
  (`/cores/NN.sys`, with the core image's CRC, main/storage.c). The core's
  own descriptor is the authority: it replaces the kept copy at every
  launch, and a core that answers with none removes it.
  - With a kept copy, the files are checked **before** the FPGA is
    configured, so a missing ROM costs no core load.
  - The first launch of a core (nothing kept yet) checks them after
    configuring.
- **Checks:** each ROM exists and has exactly its size. Otherwise the launch
  stops and the failed-launch screen names the file:
  `Missing ROMS/COCO2/SYSTEM/BAS12.ROM`, or `BAS12.ROM: 4096 bytes, needs
  8192`.
- **Starting the core without a file:** picking it in the menu's core list,
  or loading it from the web page (`/api/cores/N/load`), is a launch with no
  file for a core that has a kept descriptor. The first time (none kept),
  the core is loaded, its descriptor read and kept, and then it is
  launched.
- **Hidden folders:** every folder named in a kept descriptor is left out
  of game browsing: the TV browser and the web page's ROM folders. The raw
  card listing (`/api/card`) still shows it.
- **A failed check at a core's first start:** the core was loaded to read
  its descriptor, so the menu core is put back before the failed-launch
  screen (main/sysflow.c). Learning or changing a descriptor also drops the
  web page's cached ROM-folder list, so the folder disappears at once.
- **Host test:** tools/sysrom_test.c (the parser, hidden folders, the first
  start with a missing ROM, the folder list after a descriptor is learned).
- **The core's side:** clear its loaded flags when core_ctrl[0] rises, mark
  each ROM loaded when its last byte arrives, and at the release report
  bit 1 with a message if any is missing (an older S3 firmware streams
  none).

### Arcade sets from MAME zips (tangCade cores)

The design is tangCade docs/LOADING.md. A `.zip` given to `card_launch`
(the SD browser, `POST /api/play`) is an arcade set:

- The core describes the sets it runs at core registers 0x4800-0x5FFF (AS1
  text, read-only; main/arcade.h). The set is the zip's name without
  `.zip`, looked up in the running core's own list.
- Each file of the set is found in the zip (then in the set's other zips,
  from the same folder) by CRC-32 and size, inflated and checked into one
  PSRAM buffer. Nothing is streamed until every file has passed. With a
  kept set list (below) this happens before the core is configured, so a
  missing or bad file never replaces the menu core; the launch then checks
  that the running core's set lines are still the kept ones ("The arcade
  core changed; the library was updated" otherwise, the new list kept).
- With the core held, each file is streamed to each of its addresses, then
  the set number goes to **0xB09** (read back), then volume and options
  as for any file, then release. The core checks every region of the set
  at the release and reports bit 0, or bit 1 with its message (0xB20).
- **AS2: optional files** (tangCade galaga/docs/DESIGN.md "Optional
  files"). A list starting `AS2\n` is AS1 plus one thing: a file line
  starting with `?` is optional (Galaga's `?54xx.bin`, from `namco54.zip`
  beside `galaga.zip`). In AS1 `?` stays an ordinary name character; older
  firmware reads an AS2 list as no set list, so it never runs a set with
  the wrong meaning. An optional file that no zip of the set holds (no
  member of its CRC and size, none of its name; or its zip not found:
  FatFs FR_NO_FILE or FR_NO_PATH, nothing else) is **absent**: skipped,
  logged, its room in the buffer zeroed, nothing streamed to its
  addresses. Present but wrong (a member of its name with another CRC or
  size, damaged; its zip there but unreadable, any other open error, or
  empty or not a zip) fails the launch, as for any file. A set has at
  most 8 optional files; a list with more is broken. The kept buffer keeps each file's presence, so
  Reset game streams exactly what the launch did; adding or removing the
  zip changes the next launch only. The kept-against-running comparison
  includes each file's optional mark.
- **0xB0A** (read only, a core whose list has optional files): bit k =
  the set's k-th optional file (in list order) arrived complete at every
  one of its addresses, latched at release. A file complete at some of
  its addresses and not others, or partly written, fails the launch (the
  core's message names it). After
  release the S3 reads it and fails the launch if it disagrees with what
  it streamed ("the core's optional files (0x..) disagree with the stream
  (0x..)"). A core decides from it, never from a file's name: e.g. Galaga
  runs the 54XX's program only when bit 0 is set.
- A problem with the list or the files names itself (`pacman.zip: missing
  pacman.6e`, `pacman.6e: CRC is 1234abcd, needs c1e6ab10`, `pacman.zip:
  damaged (inflate)`, `galaga.zip is not a set this core runs`), and the
  menu core comes back with the failed-launch screen. That holds when a
  game is already running (a launch from the web page): the menu core is
  loaded back, and the game that was running is not left half-replaced.
- The checked files are kept in PSRAM while the game runs: Reset game
  streams them again without reading the zip. Exit, any other launch, or
  anything else that replaces the running core (a core loaded, a flash
  write, verify or backup, reload, erase: main/ops.c) frees them; a check
  made for a launch still under way is kept until that launch uses it.
- **Kept lists and discovery:** each core's list is kept in
  `/cores/NN.sets` with its image's CRC (main/storage.h), after every zip
  launch. A core with system `Arcade` and nothing kept for its image is
  loaded once while the menu core is idle on the home screen (never during
  a game), held, its list read, and the menu core loaded again ("Reading
  arcade core: NAME"). A list that could not be read is tried again after
  Refresh library; one read and found absent or broken is kept as that.
  The file is written whole beside the old one and then renamed over it;
  if saving fails, the old file stays and the core is not read again until
  Refresh library or a change to the stored cores.
  The web page's cores list shows each arcade core's state (`sets`),
  counted without reading past the 6144-byte list.
- **The library:** the Arcade system lists the zips under ROMS that a kept
  list of an `Arcade` core names, titled from the list (INFO/INDEX.TXT
  names win), and launches each in the highest-ranked core naming it.
  Device zips and sets no core runs are not listed. Test builds (no
  system) claim nothing; the SD browser and `/api/play` still reach them.
- **Host tests:** tools/arcade_test.c (every AS1 rule; AS2: the '?'
  mark, an optional file loaded, absent with or without its zip, found in
  the game's own zip, present but wrong, its zip damaged or empty, more
  than 8 optional files, the comparison
  counting the mark; zips built with
  zlib, good, damaged and unsupported; which core claims a zip; a changed
  set; optionally a real zip), tools/storage_test.c (kept lists through
  swap, move, delete and a replaced image). The S3's inflate (main/arcinf.c,
  the ROM's tinfl) is exercised on the board only.
- **Deferred** (2026-12-03, until the loader is finalized): the
  0xB08 Monitor setting and portrait menus
  (tangCade docs/VIDEO.md).

## 2. Input and the way home (required)

- `fabric/usb/tl_usb.v` on pins 27/28: the S3 enumerates pads and keyboards
  (hubs too) and the fabric polls them. The core reads two 16-bit pad words,
  player 1 and 2 (docs/USB.md, "Pad word"): up down left right A B X Y L R
  select start L2 R2 home. Keyboards come in as pads (arrows, Enter, Esc...).
  A machine with a keyboard (the CoCo) also takes the raw keyboard report,
  `kbd[63:0]` and `kbd_stb` from `tl_usb_port` (docs/USB.md, "Raw keyboard
  report"). Its joysticks read `jpad1`/`jpad2`, the pad words without
  keyboard slots (docs/USB.md, "Pads without keyboards").
  A machine with analog joysticks also reads `jaxis1`/`jaxis2`: each
  player's sticks normalized to 0-255 (128 centre) with a valid bit per
  stick, and `dpad`, the directions held by a control that isn't a stick,
  for overriding (docs/USB.md, "Analog sticks").
- `fabric/hotkeys/tl_hotkeys.v`: Select+Start held 1 s, Home, or F12 raise
  `menu_req`. The S3 then opens the in-game menu, or loads the menu core if
  the core has no menu window (register 0x900 doesn't answer).
- While the in-game menu is open (core_ctrl[2]), hide the pads from the
  machine until every button is released after Resume (docs/OSD.md, Resume).

## 3. The in-game menu (required)

`fabric/osd/tl_osd.v` draws the menu window over the core's picture (32 x 14
cells at 16x32, 4 BSRAM): pixel x/y in, colour out two pixel clocks later.
The core dims its own picture outside the window, freezes the machine on
core_ctrl[1], and keeps the video timing running (above). The S3 runs the
menu itself. Today it shows Resume, Save/Load state (if 0xD03 = 1), Volume,
Picture/Scaling/Overscan (if 0xB00), Controllers, Reset game and Exit to
menu.

### Core options (fabric/coreopt/tl_coreopt.v)

A core lists its own settings and the S3 shows them in the in-game menu
(before Controllers), as `Label  < Value >` lines like Picture's. Left goes
back, Right or A goes on, wrapping. Nothing about the core is coded in the
S3. Use it for machine switches and settings (Atari: difficulty switches,
Color/B&W).

    tl_coreopt #(.NOPT(3),
        .DESC("TO1\nLeft difficulty=B,A\nRight difficulty=B,A\nTV type=Color,B&W\n"),
        .DEFAULTS(64'h000)) opts (.clk(<shell clock>), <creg port>, .opt(opt));

- 0xE00-0xEBF: the descriptor, read-only text, at most 192 bytes:
  `TO1` or `TO2`, then one line per option, `Label=Value0,Value1[,...]`.
  Labels 1-17 characters, values 1-7 characters, 2-8 of them (`TO2`: 2-16).
  Option i is line i. The S3 stops at the first line that breaks these
  rules (it and the ones after are not shown), so an option never lands on
  another's register.
- `TO2` only: a line starting with `~` is a per-game option (the `~` is not
  part of the label). Its value 0 must mean Auto (the core decides, as
  without the option). The S3 keeps per-game choices per core and ROM in
  `<rom dir>/OPTS/NAME.Cnn` (nn: the shell core id in hex), one
  `Label=Value` line per option not on Auto, written as OPTIONS.TMP and
  renamed. No file (or a line it does not know) means Auto. They are
  written at launch with the others, so the core has them at release; the
  in-game menu says "This game; applies on restart". Use them to repair
  one ROM the core gets wrong (Atari: Cart type, Cart RAM). A per-game
  override must not turn checking off: the core still refuses a file the
  chosen setting cannot run, with its own message.
- The S3 keeps a copy of each stored core's descriptor (`/cores/NN.desc`,
  with the core image's CRC, so a replaced core's is not used), read at
  every launch before release, so launches that then fail count. That is
  how the failed-launch screen and the web page's ROM library (Options)
  show per-game options while another core is loaded. A core that has never
  run has none yet.
- 0xEC0 + i: option i's value index (rw). `opt[4*i +: 4]` gives it to the
  core (synchronise it into the machine's clock). The power-up value is
  the core's default, from DEFAULTS; a core reset leaves it alone.
- The S3 reads the descriptor and the current values when the in-game menu
  opens. A change is written at once (the game sees it on resume) and saved
  per core id (per-game ones: in the ROM's file). At every launch the saved choices are written while the
  core is still held ("Loading a file", step 5). Saved choices are dropped
  when the descriptor text changes (a CRC of it is saved with them), so a
  rebuilt core with different options starts from its own defaults.
- Up to 16 options. The in-game menu scrolls when the list is longer than
  its window.

Picture (0xB00) and turbo (0xB01) keep their fixed registers: the S3 saves
them per core id with their own rules.

## 4. Sound (if any)

Hand signed 16-bit samples, clk48 domain, to `fabric/audio/tl_audio_out.v`.
It applies the master volume (register 0x800, set by the S3 before the
machine starts) and drives the I2S amp. Use the core's own loudness as unity.
There's no per-core volume trim.

## 5. Battery saves (if the media has them)

`fabric/save/tl_save_mirror.v` mirrors every write to the save RAM into
BSRAM. The S3 reads it while the machine runs and writes
`<media folder>/SAVES/<name>.SAV` (3 s after the last write, at most once a
minute, never pausing the game). It restores through stream 0x400000 before
the core is released. docs/SAVES.md has the NES details. A core whose save
isn't a plain RAM window (tapes, disks) needs its own plan before building.

## 6. Save states (optional, big)

The NES engine (tangLoaderNES `jsj/tl_nes/tl_nes_ss.sv`) chains every state
register through one shift path and moves the RAMs through register windows.
The S3 writes 512-byte-aligned parts so the big ones stream card -> core
without the S3. docs/STATES.md describes the file and the engine. A new core
uses format 3 (docs/STATES.md "Format 3"): the same session/burst registers
plus commit (0xD08 = 3), an identity at 0xD0C-0xD11 and a region
descriptor at 0xD20 that the S3 builds the file from, so no firmware change
is needed. The Atari 2600 core (tangLoaderAtari2600 src/a26_machine.vhd) is
the example. Leave states for last.

## 7. Media and file types

**File types per core (2026-11-26).** Each stored core carries the file
extensions it opens and, optionally, its libretro system name for ROM info.
They live next to the core on the S3 (`/cores/NN.meta`, `core_meta_t` in
main/storage.h), not in the bitstream, so they can change without
re-uploading. They follow the core through reorder, promote and delete.

- Set at upload: the web page's Opens / ROM info fields, or
  `tools/fs2core.py --upload ... --types a26,bin --db "Atari - 2600"`.
  Change later: Cores, Types, or `POST /api/cores/N/meta?types=&db=&sys=&label=`.
  `sys` is the system on the loader's home screen (docs/LIBRARY.md,
  "Systems and their cores"); a core without one is a test build, off the
  home screen.
  Leaving them out when replacing a core keeps the old ones; a new slot
  starts with none.
- Opening a file uses the stored core that claims its extension. When two
  or more do, the menu asks ("Open X with:"); so does the save-state
  browser ("Play X from slot N with:"), never guessing. With none it says
  so. A format-3 state file records the core that made it, and the browser
  and the web page's play use that core when it opens the file type; NES
  (format 2) files mean the NES core. A load is refused by a core whose
  engine version (0xD03) differs.
- The in-game menu's title is the running core's name without
  "tangLoader ", found by the FPGA's usercode each time the menu opens (a
  reorder or a load from the web cannot leave a stale title).
- The web page's ROM library takes one system per run: when a folder's
  files are claimed by cores with different system names (a shared .bin,
  a mixed folder) it asks which, and lists only that system's files.
- The per-core rules are keyed by the shell core id, not the file: only the
  NES core (0x02) gets iNES header parsing, battery-save restore and save
  board detection, and its 0xB02 cart options. Other cores get none of that
  until they define their own.
- Cores stored before this get "nes" once if their name contains NES.

ROM info (the web page's ROM library) uses the system name of the core that
opens the folder's files: its No-Intro checksums, libretro metadata and
`libretro-thumbnails/<name with _ for spaces>` box art. The checksum is the
file's CRC-32; for iNES files the header is left out (the S3 returns both,
`GET /api/card/crc`).

For a new machine, decide in the core's repo and write down:

- the file types it opens, and whether a file is streamed whole into the core
  at 0x000000 (cartridge ROMs: Atari 2600 `.a26`/`.bin`, CoCo `.ccc`/`.rom`)
  or needs a different model (CoCo `.dsk` disks and `.cas` tapes: a disk is
  read and written by sector while the machine runs). Sector-level media is
  new to the platform and needs a shell/loader design here first;
- how the core says a file is good or unsupported (core_status bits);
- what a battery save or a save state is for that machine, if anything.

ROM info (clean names, box art; docs/ROMINFO.md) works in any ROM folder
whose core has its system name set (above). No firmware change per system.

## 8. Build, upload, test

- Build with Gowin's gw_sh from the core repo (tangLoaderNES:
  `zsh jsj/tl_nes/run.sh` -> `.../impl/pnr/tl_nes.fs`). Give the bitstream a
  UserCode (the .fs CheckSum is used if none) so the web page can tell which
  stored core is running.
- Store it: `python3 tools/fs2core.py <fs> --name "tangLoader <SYSTEM>"
  --upload http://tangloader.local --id N`, or the web page's Add core. Put the
  system's name in the core's name (e.g. "tangLoader Atari 2600").
- Load into SRAM to test (`POST /api/cores/N/load`). Use slot 0 and the
  Nano's flash only for the menu core (promote needs explicit operator approval).
- Before uploading or loading a core, check `GET /api/shell` and the save
  status, in case a game is running.
- Bitstreams (`*.fs`) and game files stay out of git.
- Return to the menu must work before anything else: the hotkey, then the
  in-game menu's Exit. The S3 also reloads the menu if it finds the FPGA blank.

### VHDL: no input port may have a default value

Gowin's VHDL synthesis (V1.9.12) doesn't reliably wire an input port
that has a default value (`Rdy : in std_logic := '1'`). The port can
come out connected to an unrelated net. GHDL runs the same source
correctly, so source simulation can't catch it.

- **Atari 2600:** the CPU's `Rdy` was wired to the paddle-enable logic and
  the machine stalled (tangLoaderAtari2600 docs/STATES.md 11.1b).
- **Pac-Man:** the machine's RAM clocks were wired to an option's decode,
  giving 260 timing failures and the wrong BSRAM count (tangCade
  pacman/upstream/PROVENANCE.md, edit 4).

Before the first build of any core with VHDL in it, take the defaults
off every input port and connect every input at every instance, using
the value the default had. Find them with

    grep -niE '^\s*[a-z_0-9, ]+:\s*in\s+[^;]*:=' <the VHDL files in the build>

A port with a default that every instance connects explicitly is safe,
but removing the default anyway keeps a later instance from depending on
it. Generics with defaults are not affected. A short netlist check
(Gowin's netlist in Icarus Verilog against the source in GHDL, a few
hundred thousand clocks; tangLoaderAtari2600 sim/netlist) catches this
and any other mis-synthesis.

## Checklist for a new core

1. Core id registered in docs/SHELL.md.
2. Pins as above; 1024x600 at 57.6 MHz video with a fixed frame length.
3. tl_shell with core_ctrl bit 0 reset-while-loading, core_status bit 0
   loaded OK / bit 1 can't run this file; media length at 0xB04 if the
   core needs it ("Loading a file").
4. tl_usb + tl_hotkeys; pads hidden after Resume until released.
5. tl_osd window, pause on core_ctrl[1], dim outside the window.
6. tl_audio_out for sound (register 0x800).
7. Optional: 0xB00 picture options, 0xB01 turbo, the core's own options
   (tl_coreopt), save mirror, save states.
8. File types and the media model written down in the core repo; the
   types and system name given at upload (section 7). Loader changes
   requested from this repo, not patched in the core repo.
9. VHDL in the build: no input port has a default value, and every
   instance connects every input (section 8).

Core display names: expand a core on the web page and choose Rename. The optional
`label` metadata field overrides the uploaded name (63 UTF-8 bytes maximum);
an empty label restores it. This does not rewrite the core image or change its
system, main-core rank, file types, or artwork associations. The label follows
the core when moved or swapped.
