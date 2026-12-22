# tangLoader in-game menu (OSD)

One platform hotkey opens a menu over the running game, with the console
paused. A core opts in by including `fabric/osd/tl_osd.v` and
`fabric/hotkeys/tl_hotkeys.v`; the S3 side is `main/osd.c`.

## Hotkey (fabric/hotkeys, tl_hotkeys)

From the USB pad words, any player:

| keys | |
|---|---|
| Select + Start held 1 s | every pad, including pads without Home |
| Home (pad bit 14) | pads with a Home button; keyboard Home |
| F12 (pad bit 15, keyboards) | |

It raises the shell's menu request flag (docs/SHELL.md). The S3 opens the
in-game menu if the core has one (register 0x900 = 1), otherwise it loads the
main menu core. While the menu is open the hotkey closes it again.

The V2 controller targets a 50 ms wait between shell status checks during
play. When USB is ready, routine controller, settings and battery work keeps
a 250 ms interval unless the OSD is requested or open. Work and lock waits
add to polling time. See [timing diagnostics](WEB_DIAGNOSTICS.md).
The Select + Start hold duration is unchanged.

## Menu

Resume / Save state / Load state / Screenshot / Volume / Picture / Scaling / Overscan /
the core's own options / Controllers / Reset game / Save & exit / Exit to loader, plus the
core name and the ROM name. Items the core lacks are left out and the rest
close up; the list scrolls (arrows at the right edge) when it is longer than
the window's 10 rows.

- The core's own options (tl_coreopt, docs/CORE_PROTOCOL.md "Core
  options"): one line each, Left/Right or A change them at once, saved per
  core id and set again at every launch. Up/Down move (repeat when held), Left/Right change
the volume on the Volume line (2 dB steps, saved in NVS), A or Start choose,
B resumes.

- Picture (8:7 / 4:3 / Stretch) and Scaling (Smooth / Sharp): Left, Right or
  A change them (Picture cycles, Left goes back); the change shows at once
  behind the menu. Saved per core id in NVS and applied whenever that core
  starts. Shown only for cores with register 0xB00 (bit 0 = 4:3, bit 1 =
  sharp, bit 2 = stretch to the full width; power-up value from the core's
  build). NES defaults: 8:7, Smooth. NES stretch is exactly 4x (1024 wide).
Keyboards: arrows, Enter, Esc (docs/USB.md mapping).

- Controllers: the Controllers screen (docs/USB.md): players, pad set-up and,
  for cores with register 0xB01, the turbo rate (0 off, 1 = 10/s, 2 = 15/s,
  3 = 30/s; saved per core id; NES default 15/s). B goes back to the menu.
- Resume: unpause. Buttons held at that moment do not reach the game: the core
  keeps the pads blocked until every button is released.
- Reset game: reload the ROM from the card (`card_launch`). A core started
  without a file (DOSPGA), or loaded directly from the menu or web page after
  a game, is reset instead (CORE_CTRL bit 0 for 20 ms), never handed an older
  game's ROM; the window then shows no game name.
- Controllers is left out when the core has no tangLoader USB block (register
  0x000 does not answer; DOSPGA keeps its own USB host).
- Exit to loader returns to the main menu.

- Overscan (Show / Hide): Hide blacks out the 8-pixel border an old TV did
  not show, on all four sides like a CRT (NES: rows 0-7 and 232-239, columns
  0-7 and 248-255; register 0xB00 bit 3, saved with the picture options).
  Blanked, not cropped: the scaling and the picture's place stay the same.
  Games park things there, e.g. Punch-Out's black square top left (a sprite
  on the MMC2 latch tile), and SMB3's left-column mask and scroll seam on the
  right. (Before 2026-11-25: top and bottom only.)
- Save state / Load state (cores with save states, register 0xD03 = 1;
  docs/STATES.md): a two-row strip at the bottom with the picture above,
  not dimmed. Games the core cannot save show "(not this game)". Save & exit writes the resume point.
  Exit to loader preserves it. Choose Continue in the loader to resume.

## Screenshots

On NES, Atari 2600, Pac-Man, Galaga, Dig Dug and Arkanoid, select
**Screenshot** in the in-game menu to save
a BMP in the card's `SHOTS` directory. The menu displays the filename.
The image contains the native game frame with the OSD omitted.

On the web Board tab, **Download game screenshot** saves the image in the
browser. API clients can send `POST /api/screenshot` with the header
`X-TangLoader: 1` to receive the same BMP. A running game pauses briefly
for capture and resumes. A game already paused in the OSD stays paused.

## Window (fabric/osd, tl_osd)

32 x 14 text cells, 8x16 tangLoader Console font (Terminus-derived) drawn 2x (16x32 pixels), at X0/Y0 on the
core's screen (NES: 256, 76 on 1024x600). 4 BSRAM.

- Text: shell stream to core addresses 0x800000 + (row * 32 + col) * 2,
  byte 0 char, byte 1 attr = {bg, fg} (VGA palette). The core routes stream
  bytes with addr[23] set to the OSD instead of its own loader. The S3 writes
  4 rows per stream.
- Video: x/y in, BGR5 colour out 2 pclk later with [15] = opaque. Outside the
  window the core shows its own picture dimmed.
- Parameter YS (2026-12-01): vertical scale, 2 (default, 16x32 cells) or 1
  (16x16 cells, a 512 x 224 window): DOSPGA's 400-line DOS modes have no room
  for 448 lines. YS = 2 is pixel-identical to before (simulated in all
  window modes).
- Register 0x900: OSD version (3), read-only.
- Register 0x901 (v2): [3:0] strip mode: only the first N text rows, as a
  strip ending at line YB (NES 584); [6] (v3) blank: opaque black outside the
  window, hiding the picture (an empty save-state slot: no frame-buffer
  write); [7] the core's picture is not dimmed (nodim output; NES:
  nes_video `dim`).
- Register 0xB00 (in the core, not tl_osd): picture options, see above.
- Register 0xB01 (in the core): turbo rate, see above. NES: X/Y hold A/B on
  for N frames and off for N frames (N = 3, 2, 1), counted from the first
  whole frame after the press.

## core_ctrl (CORE_CTRL op)

| bit | |
|---|---|
| 0 | loading (ROM stream) |
| 1 | pause |
| 2 | menu window shown |

The S3 sets 0x6 to open and 0 to close.

## NES pause without losing the monitor's sync

The NES screen has a fixed timing: 624 lines per frame, every frame, 60.096 Hz
(a real NTSC NES: 60.099 Hz). One free-running NES frame is 620.4 of those
lines, so the NES is held (the whole-system stall in nes.v) for the
difference (`jsj/rtl/nes_video.sv`): 7 frozen clocks at the start of every
scanline (1834 per frame, spread thin so the audio never shows it), and the
rest (~0.4 line) at the end of scanline 3, until the screen reaches line 622.
One NES frame per refresh, no tearing, NES speed and pitch as on a real NES.
(Until 2026-11-24: 621 lines, 60.39 Hz, 0.5% fast.)

- The in-game menu's pause keeps that hold on; the screen timing never
  changes, and on resume the NES leaves at line 622 as in every frame.
- Game start: the screen runs while the ROM loads; the first hold puts the NES
  in step within one frame.

History (2026-11-23): genlock by varying the frame length (frames of 620 and
621 lines, 640 or 622 while no game ran) made the test monitor blank a few
seconds after every launch while it re-synced; a fixed-length test build
showed no blank, so the hold became the lock.

Simulation: tangLoaderNES `jsj/sim/run_pause.sh` (every frame 624 lines,
released in step each frame, through pause and resume; prints the frozen
clocks per frame from each hold). Debug: core
registers 0xC00-0xCFF hold a frame event log (nes_video.sv), `usb peek 0xC00 64`.
