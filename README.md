# tangLoader

tangLoader is the menu and management platform for a Tang Nano 20K with an
ESP32-S3. Choose a system and game on the TV, manage cores and artwork in a
browser, and use the shared in-game menu, volume control and supported saves.

The menu core stays in the Nano's FPGA flash as its boot default. Game cores
load into SRAM when selected. Supported projects are tangLoaderNES,
tangLoaderAtari2600, tangLoaderCoCo2, DOSPGA and tangCade (arcade).
Game ROMs, system ROMs and commercial artwork are not part of the release pack.

**V1.0.0.** A complete fresh install from the release pack was rehearsed on
the reference unit (December 8, 2026), along with USB recovery and card
removal. Use only the release pack's files, not arbitrary build folders.

**[Download the V1 release](https://github.com/Thejayman77/tangLoader/releases)**:
firmware, cores, checksums, the complete corresponding source and license
notices. **[Report a bug](https://github.com/Thejayman77/tangLoader/issues/new?template=bug_report.md)**.
For attribution corrections or copyright questions, please
[open an issue](https://github.com/Thejayman77/tangLoader/issues/new) and
identify the file or asset concerned.

- [Installation flow](docs/INSTALL.txt), [updates](docs/UPDATE.txt) and
  [recovery](docs/RECOVERY.txt).
- [Game library](docs/LIBRARY.md), [backgrounds, logos and titles](docs/THEMES.md).
- [Writing a core](docs/CORE_PROTOCOL.md), [web/API access](docs/WEB-ACCESS.txt).
- [Licensing](LICENSING.txt) and [source export process](docs/SOURCE-EXPORT.txt).

## V1 display target

The reference display is the UCTRONICS 7-inch U6104 (UC-595) panel with an
RTD2660H controller, tested inside the enclosure. The menu and game cores
output 1024×600 active pixels at a 57.6 MHz pixel clock with 640 total lines;
horizontal totals and refresh rates vary by core. Vertical sync edges align
with horizontal sync. These are custom timings, not a standard CEA 1024×600
mode. DOSPGA retains its separate 640×480 output.

V1 display qualification targets the reference panel above. Other HDMI
displays are not yet qualified; testing them is optional compatibility work,
not a V1 release gate. Native pixel dimensions alone do not guarantee
acceptance of these input timings. Selectable resolutions are planned for V2.

Earlier builds had incorrect vertical-sync placement and insufficient
vertical blanking for the reference panel. Both were corrected. See
[video compatibility and troubleshooting](docs/VIDEO_COMPATIBILITY.md)
for the controlled findings and what to check on a similar black screen.

## Reliability notes

Galaga can intermittently stop on its startup test/options screen. This
recurred on the V1 build despite the shared startup-reset fix.
An in-game reset has been reported to recover it; pause/resume did not.
The cause is unresolved. Targeted diagnostics and root-cause work are
scheduled between V1 and V2, not as a V1 release prerequisite.

Earlier builds also occasionally lost USB input after returning from a
core. Subsequent fixes passed functional checks; normal-use observation
continues without claiming every intermittent input issue eliminated.

A gamepad's automatic layout may have only basic buttons. Set it up once in
Settings > Controllers > Set up a pad; arcade Coin and Start need it.

Filling in ROM info (box art and details) from the web page keeps the S3
busy: the TV menu responds slowly until it finishes, and a large library
takes a while per system. Faster filling is planned for V2. An image that
cannot be decoded is skipped and logged; add that game's art by hand.

For a report, record the firmware/core version, game, controller or hub,
preceding actions, and screen contents. You can recover and continue using
the unit; V1's Galaga diagnostics do not expose the CPU state needed for
root-cause capture, so users are not asked to leave it frozen indefinitely.

## Wiring

| S3 GPIO | Nano 20K test point | FPGA pin |
|---|---|---|
| 4 | TP2 TCK | 6 |
| 5 | TP5 TMS | 5 |
| 6 | TP4 TDI | 7 |
| 7 | TP3 TDO | 8 |
| GND | GND | — |

Board: ESP32-S3-DevKitC-1 (16 MB flash, 8 MB octal PSRAM). The old C3 wiring
was GPIO 0/1/3/4 for TCK/TMS/TDI/TDO.

- Optional: **220–330 Ω in series** on each line at the MCU end (not fitted on the
  bring-up rig; planned for the in-case wiring). Those four lines are
  shared with the onboard BL616. Series resistors can limit current but do
  not replace the requirement that only one controller drive JTAG at a time.
- **GND is required.**
- For bring-up, power the S3 from its own USB (the Mac console, "USB" port). Do **not**
  also connect its 3V3 to the Nano's 3V3.
- Pins can be changed in `idf.py menuconfig` → *tangLoader JTAG pins*. The probe
  needs ADC1 pins (S3: GPIO1–10). Avoid GPIO0/3/45/46 (strapping), 19/20 (USB),
  43/44 (UART0) and 35–37 (octal PSRAM).

## Building from source

The FPGA cores build against this repository's shared blocks (`fabric/`), so
check the projects out side by side:

    some-folder/
      tangLoader/
      tangLoaderNES/  tangLoaderAtari2600/  tangLoaderCoCo2/
      tangCade/  DOSPGA/   (JSJ-DOSPGA-1.0 in the source archive; any name works)

The release pack's `sources/project-source.tar.gz` holds all six in this
layout, at the exact commits of the release. The ESP32-S3 firmware builds on
its own (below; pinned dependencies in `docs/BUILD-SOURCES.txt`).

## Build and flash

```sh
. /path/to/esp-idf-v6.0.2/export.sh
idf.py set-target esp32s3
idf.py build
idf.py -p YOUR_S3_PORT flash monitor
```

## Console commands

- `ram`: free internal RAM and PSRAM, minimum free since boot, and largest free
  block (bytes). Use during web transfers or other busy work; the linker size
  report does not measure runtime heap headroom.
- `probe`: passive check. It never drives a line. It measures each line with the
  MCU's pull-up and then its pull-down:
  - `free (hi-Z)` or `resistor-pulled` (TCK shows this because of its 4.7K pulldown) is good.
  - `DRIVEN` means something, most likely the BL616, is holding the line.
- `idcode`: attaches, reads the IDCODE, then releases. It expects `0x0000081B`
  (GW2AR-18C). It refuses to run unless the last probe was clear; `idcode force` overrides that.
- `release`: makes sure the MCU is driving nothing.
- `status`: FPGA status register and usercode.
- `cores`: lists the images in the cores partition.
- `load <slot>`: erases FPGA SRAM and loads that core. Expects DONE + matching usercode.
- `reload`: the FPGA reconfigures from its own SPI flash.

Before anything drives JTAG it re-probes the lines. The BL616 releases them
only in standalone (header-power) use, via `bl616/release_jtag`.

## Shell and SD card

Cores that include `fabric/shell/tl_shell.v` let the MCU reach the FPGA's SD
card and the running core over the same JTAG wires. Contract: `docs/SHELL.md`.
Test core: `fabric/shelltest/run.sh` (Gowin IDE).

- `shell [clear]`: the running core's shell ID, status and menu-request flag.
- `sd`: initialise the card through the shell and print its size.
- `sd read <lba>`, `sd stream <lba> <n>` (shelltest core), `sd div <n>`, `sd uspeed <n>`.
- `ls [path]`: list a directory, `0:/` = first FAT partition, `1:/` = partition 2.

## Putting a core in a slot

```sh
python3 tools/fs2core.py path/to/core.fs --name NAME --upload http://tangloader.local [--id N]
```
