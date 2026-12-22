# Game library and the loader's home screen

The loader starts on a home screen that lists games by system, so nobody
has to find `0:/ROMS/NES` in the SD browser. (Phase 1 of the loader
redesign, 2026-12-02: today's text-and-picture graphics; a graphics layer
and an Arcade section come later.)

## The card protocol

The library is every game file under a `ROMS` folder:

- **Where:** `0:/ROMS` and `1:/ROMS` (first and second FAT partition), and
  their subfolders down to four levels (`ROMS/a/b/c/d`). Folder names are
  free: `ROMS/NES`, `ROMS/Nintendo/Hacks` and `ROMS/A2600` all work.
  Nothing outside `ROMS` is scanned; the SD card browser in Settings still
  reaches it.
- **What:** a file is a game when a stored core opens its extension (the
  core's file types, docs/CORE_PROTOCOL.md section 7). A file several cores
  open is listed under each of them.
- **Left out:**
  - names starting with `.` or `_` (files and folders): rename a file or
    folder to `_Something` to hide it without deleting it;
  - entries with the FAT hidden or system attribute;
  - the folders `INFO`, `STATES`, `SAVES` and `OPTS` (the loader's own);
  - folders a core's system-ROM descriptor names (docs/CORE_PROTOCOL.md,
    system ROMs; the CoCo 2's BASIC).
- **Names:** the clean name from the folder's `INFO/INDEX.TXT`
  (docs/ROMINFO.md), else the file name without its extension. Games are
  sorted by name; two games with the same name show their folder in
  brackets. A game's identity is its full path.
- **Limits:** 4000 games, 256 folders with games, folder paths under 200
  characters, file names under 96. Past them (and below the fourth folder
  level) the rest is left out and the scan says so.
- **Read errors:** a card error while scanning (mounting a partition,
  checking `ROMS`, or inside it) fails the whole read with the error and
  the folder; a missing second partition or `ROMS` folder is not an error; a partial list is never shown as the library.
  A failed read is not retried by itself: Settings > Refresh library (or
  Restart tangLoader, or a change to the cores or ROM info) tries again.

The library is read once (about 0.8 s for 60 games in 3 folders) and kept
in PSRAM. It is read again when the stored cores, their file types or
system-ROM folders change, when the web page writes ROM info or uploads a
ROM, and on Settings > Refresh library. Swapping the card is not detected:
use Refresh library.

## Systems and their cores

The home screen lists systems (the machine you play), not cores (one FPGA
build of it). Each stored core's metadata (main/storage.h `core_meta_t`)
names its system, `sys`, and one core per system is its **main** core, the
one the home screen starts. Each core keeps a rank and the main core is the
highest (ties: the lowest id), main/sysmain.h; every change is one file
write, so a failed write leaves the old main core, never two.

- A core without a system is not on the home screen. That is how test
  builds stay off the TV: upload without a system (web page: System field
  empty; `tools/fs2core.py` without `--sys`). Replacing a core in its slot
  keeps its system.
- The first core given a system becomes its main core. A second core of the
  same system does not take over: the web page's **Main** button (or
  `POST /api/cores/N/default`) switches. Reordering keeps it (the metadata
  follows the core). When the main core is deleted or given another system,
  the core that was Main before it takes over, else the lowest-numbered,
  and it is written as main then (one write), so a later upload into a
  lower slot or a reorder does not change it. A core joining a system, and
  a reorder, first make sure the main core is written that way; if that
  write fails, the join or reorder is refused with the reason.
- Other routes to any core, test builds included:
  - the SD card browser (Settings): when more than one core opens a file it
    asks which, every core that opens it listed, the home screen's marked;
  - `POST /api/play?rom=0:/ROMS/NES/GAME.NES&core=N` starts a card file in
    core N (for scripts and testing);
  - the web page's Load.
- Cores stored before systems existed got one once, from their names
  ("tangLoader NES" -> NES, "CoCo 2 v1.0" -> CoCo 2), the menu core none.
- Arcade (phase 3, built 2026-12-02): one system whose games name the
  core (board) each needs. Its games are the zips that an `Arcade` core's
  kept set list names, each launched in the highest-ranked core naming it
  (docs/CORE_PROTOCOL.md, "Arcade sets").

## Home screen (main/menu.c)

Left column:

- **Systems:** one per system, in its main core's slot order. They scroll
  when there are more than fit; Continue, Save states and Settings stay on
  screen below them. A system gets a `Start <system>` line at the top of
  its list when its core opens no files (DOSPGA), has system ROMs (CoCo 2,
  BASIC with no cartridge), or has not run yet since it was stored (it may
  have system ROMs; the line goes once it has said it has none, at its
  first launch). Start on a core that turns out to need a game (NES)
  comes straight back to its list: "NES starts with a game: choose one".
- Selecting a game with saved states opens its launch choices on the loader.
  Choose **Play fresh**, **Continue from Auto**, or a used numbered slot.
  Auto is highlighted when present. With only numbered saves, Play fresh is
  highlighted. B returns to the same game. Games without states launch directly.
- **Continue:** the game with the newest automatic state (written by Save & exit), named, with its system and age. A loads that state. It first
  checks that a stored core opens the file, then that the file is on the
  card (the card itself, not the library, which leaves files out); if not,
  it says which and leaves the saves to Save states. It never picks another
  game. With several cores that open it: the one that made the state, else
  the system's main core, else it asks.
- **Save states:** the save-state browser (docs/STATES.md).
- **Settings:** Controllers, Volume, Text size, SD card browser (partition
  1 or 2), Refresh library, Restart tangLoader.

Right side: the highlighted entry's list. Moving through the left column
only shows a system's games (nothing starts); Right or A moves into the
list, Left or B comes back. In a game list A plays. Each system keeps its
selection and scroll, also across a game and back. The selected game's
box art is at the far right (x 784, 240 wide) with its details below.

Board buttons: S1 = Down, S2 = A, hold S2 = B.

**Restart tangLoader** loads the menu core again (USB is set up again as
on any core change) and starts navigation from the top. Settings,
controller set-ups, the library and the save-state index are kept.

The SD card browser is the old file view: Back at a partition's top
returns to Settings.

## Code

- `main/library.c`: the rules and lists (host test `tools/library_test.c`).
- `main/rominfo.c` `rominfo_library_build`: the walk, one card session.
- `main/menu.c` "home": the screen, keys, Continue, Restart.
- `main/storage.c`: systems and main cores (`storage_meta_set`,
  `storage_make_default`); the rule in `main/sysmain.h` (host tests
  `tools/sysmain_test.c`, and `tools/storage_test.c` running storage.c's
  join, delete, move, swap and Main on a folder, with failing writes).
