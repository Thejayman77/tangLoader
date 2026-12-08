# tangLoader saves

## Battery saves (done)

Games with battery-backed save RAM (iNES header byte 6 bit 1: Zelda,
Metroid-era RPGs, ...) keep it on the card:

    <ROM folder>/SAVES/<ROM name>.SAV       e.g. 0:/ROMS/NES/SAVES/ZELDA.SAV

8 KB, raw save RAM ($6000-$7FFF), the same format emulators use, so files move
both ways. Two boards differ (see "Bigger save RAM" below): SOROM games keep
the 8 KB that has the battery, and the one EWROM game keeps 32 KB. Save states are in `<ROM folder>/STATES/` (docs/STATES.md); loading
one changes the save RAM, which the next auto-save writes.

### When

- Launch: the .SAV is streamed into the core before it starts. No file: the
  save RAM starts as zeros (except a ROM with a trainer, which owns $7000).
- Auto-save: 3 s after the game last wrote its save RAM, at most once a minute,
  and only if the contents differ from the file. The game never pauses for it.
  (Not for the 32 KB EWROM game: see below.)
- Exit to menu / Reset game (in-game menu): written first if changed.
- Loading another core from the web page or console while a game runs: written
  first if changed, as Exit does (`save_before_replace`).
- Not covered: an S3 restart mid-game (the S3 forgets which game is running).
  Up to the last auto-save is kept.
- Power off: whatever the last auto-save wrote (at most about a minute old).

The file is replaced so that a failure or a power cut at any point leaves the
old save or the new one, never neither (`main/savefile.c`): NAME.TMP written
and closed, the old NAME.SAV renamed to NAME.BAK, NAME.TMP renamed to
NAME.SAV, NAME.BAK deleted (a failed second rename puts NAME.BAK back). A
launch reads NAME.SAV, or NAME.BAK when NAME.SAV is missing (stopped between
the renames), without writing the card; the next write first puts any such
leftover right. A NAME.TMP is never read. Host test, with a failure and a
power cut at each of the replace's 11 card operations, and a write failing
before and after Reset game: `tools/save_test.c` (the build line is in it).

A failed write stays failed through Reset game: the same game launched again
keeps the warning and compares its save with the file at the next poll, so the
write is tried again; it clears only when a write succeeds.

### How

- Core (`fabric/save/tl_save_mirror.v`): every CPU write to the save RAM is
  also written to a BSRAM copy (8 KB, 4 BSRAM). The S3 reads that copy through
  the core register port while the game runs:
  - 0x8000 + n: save RAM byte n
  - 0xA00: size in KB (8); 0xA01/0xA02: game-write counter (changes = written)
  - restore: shell stream to core address 0x400000 + n (addr[22]) while
    core_ctrl[0] is held; the core writes SDRAM 0x3C0000 + n and the mirror.
- Shell v4 (docs/SHELL.md): CREG_BLKRD reads 512 registers into the buffer;
  SD_WRBLK writes the buffer to the card (CMD24 from the S3).
- S3: `main/save.c` (when), `main/cardfs.c` card_save_write (the only card
  write; FatFs is write-protected otherwise), `main/sd.c` sd_write (each block
  read back and compared, 3 attempts).
- Console: `save` (status), `save now`, `save test` (writes, reads back and
  deletes 0:/ROMS/NES/SAVES/TLTEST.SAV).

Simulation: `fabric/save/sim/run.sh` (mirror, counter, CREG_BLKRD, SD_WRBLK
against an SD model). Board 2026-11-23: self-test MATCH; Zelda with no file
started from zeros and auto-saved; relaunch restored it and the mirror equalled
the file.

### Bigger save RAM

North American boards with more than 8 KB of cartridge RAM (Mesen's game
database, nesdev MMC1/ExROM pages):

- MMC1 SOROM (3 Koei games): 16 KB, two chips, only one with the battery.
  Bit 3 of $A000 picks the chip (0 = the battery one, as Mesen maps it). The
  core banks it (cart option bit 0): the battery chip is SDRAM 0x3C0000, the
  mirrored page, so the .SAV stays 8 KB; the other chip is 0x3C2000 and goes
  only into save states. Before this both chips landed on the same 8 KB.
- MMC5 EWROM (1 game): 32 KB, all battery. The .SAV is 32 KB. The first 8 KB
  is mirrored as usual; writes anywhere in the 32 KB count as game writes
  (cart option bit 1), and at a save the S3 reads 0x3C2000-0x3C7FFF through the
  save-state engine. The game is held for that read, about 0.6 s with today's
  JTAG speed (40 KB/s), so this game has no auto-save: it is saved on Exit to
  menu / Reset game (and console `save now`). Power off mid-game loses what
  changed since (save states still cover it). Final decision, 2026-11-25: the game
  running smoothly beats auto-saving it, whatever the JTAG speed.
  Restore streams all 32 KB (stream addresses 0x400000-0x407FFF).
- Other MMC5 boards (EKROM, ETROM) keep their battery RAM in the first 8 KB.

Detection (`main/cardfs.c` board_of): the NES 2.0 header (byte 10: 8 KB RAM +
8 KB NVRAM with CHR RAM = SOROM; 32 KB NVRAM on MMC5 = EWROM); for iNES 1
headers, the CRC32 of the ROM data after the header against a list of the four
games (read only for battery games with those boards' ROM sizes). Cart options
are core register 0xB02, written at every launch; a core without it reads back
wrong and the S3 falls back to 8 KB. Console `save sdram` reads the first 8 KB
through the engine and compares it with the mirror (the 32 KB read path).

Limits: FDS disks are not saved.

## Arcade saves (high scores)

An arcade core whose board kept its high scores (Dig Dug's EAROM: tangCade
`digdug/docs/DESIGN.md` "On the card") mirrors that memory with
`tl_save_mirror` and tells its size in bytes: 0xA00 reads 0 (under 1 KB),
0xA03/0xA04 give n. The file is `<zip folder>/SAVES/<zip name>.SAV`, exactly n
bytes, the chip's contents (Dig Dug: 64 bytes, as MAME's `nvram/digdug1/earom`).

- Launch (`main/cardfs.c` `arcade_save`, in the zip launch, after the ROMs,
  before release): the file is streamed to 0x400000. No file: the core's blank
  (Dig Dug: 0xFF) stands and the game writes its own default table, which is
  then saved. A file of another size is not restored, left on the card, and
  this launch saves nothing.
- Reset game: nothing is streamed; the chip keeps the scores (written to the
  card first, as for every game).
- Auto-save: 3 s after the last change, with no once-a-minute limit (the game
  changes it only when a high score goes in).
- Exit, Reset game, another core loaded: written first if changed.
- Clear high scores (in-game menu, shown for a game with an arcade save; A,
  then A again on "Sure?"): the game is launched again as Reset game with the
  core's blank (0xFF) streamed into its save, and the blank file is written at
  once (`card_arcade_clear_next`, `save_clear`). The game boots, finds it blank
  and writes its own default table, which is then saved as any change.
- A failed write: the in-game menu says "High scores not saved" ("Game save
  not saved" for an NES game) each time it opens, until a write succeeds; the
  console's `save` names the error. The old file stays.
