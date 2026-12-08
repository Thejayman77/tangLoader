# tangLoader shell: the MCU <-> core contract (version 2)

Every core that works with the tangLoader menu includes `fabric/shell/tl_shell.v`.
The shell gives the MCU (ESP32-S3) a path into the running core over the same four
JTAG wires that load bitstreams, through Gowin's GW_JTAG user registers. No extra
wiring.

The SD card stays wired to the FPGA (DOSPGA's pins). The shell only moves bytes and
512-byte blocks. The MCU runs the SD protocol (init, CMD17/CMD18/CMD12) and the
filesystem (FatFs), so protocol fixes are firmware changes, not rebuilds.

## Why the core must fetch its own ROM

SDRAM is not refreshed while the FPGA reconfigures (about 1.6-4 s), so the menu
core cannot leave a ROM in memory for the next core. After the MCU loads a game
core, it tells that core's shell which card sectors to stream into its memory.

## JTAG access

| IR | Register | Width | Use |
|---|---|---|---|
| 0x42 (ER1) | command / response | 32 | one command per scan |
| 0x43 (ER2) | buffer window | 8*n | bulk bytes to/from the 512-byte buffer |

The MCU allows only these two instructions on the user path (`ops_user_scan`,
`POST /api/jtag`), so a user-path bug cannot erase or reconfigure the FPGA.

GW_JTAG facts measured on the board (tangLoaderNES f75b832):
- the four pad ports must be top-level ports named `tck_pad_i`, `tms_pad_i`,
  `tdi_pad_i`, `tdo_pad_o`, with no .cst entries;
- `shift_dr_capture_dr_o` is high only in Shift-DR; `test_logic_reset_o` is stuck
  at 1 and is not used;
- the outputs are not on a clock network, so the shell oversamples them with the
  core's clock and filters TCK (`FILT` equal samples). The MCU reads the shell
  clock with CLKINFO and times each TCK phase to >= 16 shell clocks.
- `tdo_erN_i` must be stable around TCK falling edges: registers preload while
  idle and shift on rising edges.
- MCU side: each TCK phase must really last >= 16 shell clocks (300 ns minimum).
  On the ESP32-S3, GPIO writes can queue on the bus while WiFi is busy, so a
  timed pulse can arrive shorter than intended; the fast path waits for each
  write to land (memw + read-back) before timing. Without that, the shell
  missed edges (one-bit slips) under WiFi load.

### ER1 command word (scanned in)

    [31:24] op    [23:0] arg

The command executes at Update-DR. Its result is captured by the NEXT ER1 scan.
The MCU usually follows a command with NOP scans until `busy` is 0.

### ER1 response word (captured)

    [31:8] data (latched result of the last command)
    [7:4]  low nibble of the last op (sanity check)
    [3]    0
    [2]    menu request (sticky until FLAGS_CLR)
    [1]    error (last command failed or was refused)
    [0]    busy

`busy` is bit 0 on purpose: bit 0 leaves the register first, before the rest is
frozen, and it only ever goes 1 -> 0 after `data` is valid.

### Ops

| op | name | arg | data | notes |
|---|---|---|---|---|
| 0x00 | NOP | - | unchanged | poll |
| 0x01 | ID | - | 0x544C04 ("TL", shell v4) | low byte = version (v1-v3 cores answer 0x544C01-03) |
| 0x02 | STATUS | - | {core_id[7:0], core_status[15:0]} | |
| 0x03 | INFO_LO | - | {8'h0, core_info[15:0]} | |
| 0x04 | INFO_HI | - | {8'h0, core_info[31:16]} | |
| 0x05 | CLKINFO | - | shell clock in kHz | v2; the MCU derives SD dividers from it (v1: assume 108000) |
| 0x08 | FLAGS_CLR | bit0: menu request | 0 | |
| 0x10 | SPI_CFG | [0] cs_n, [15:8] div | 0 | SCK = clk / (2*(div+1)) |
| 0x11 | SPI_XFER | [7:0] byte out | {16'h0, byte in} | busy while shifting |
| 0x12 | SD_RDBLK | [0] dest: 0 buffer, 1 core stream | {8'h0, token, 8'h0} | waits for start token 0xFE, moves 512 bytes, drops CRC. error on timeout or error token |
| 0x13 | BUF_PTR | [8:0] ptr, [16] ER2 writes buffer | 0 | |
| 0x14 | BUF_STREAM | [9:0] n (0 = 512) | 0 | v2; buffer bytes 0..n-1 -> core stream at ROM_ADDR (screen data, small blobs) |
| 0x15 | CREG_BLKRD | [9:0] n (0 = 512) | 0 | v4; n core registers from CREG_ADDR (auto-increment) -> buffer 0..n-1. error if one does not answer |
| 0x16 | SD_WRBLK | - | {16'h0, data response} | v4; sends 0xFE, buffer 0..511, two CRC bytes, reads the data response (error unless accepted). The MCU sends CMD24 before and polls SPI_XFER for the end of busy after |
| 0x20 | ROM_ADDR | [23:0] address | 0 | next core-stream byte address |
| 0x21 | CORE_CTRL | [23:0] value | 0 | drives `core_ctrl` |
| 0x22 | CREG_ADDR | [15:0] address | 0 | v3; core register address (auto-increments after each WR/RD) |
| 0x23 | CREG_WR | [7:0] value | 0 | v3; write one core register. error if nothing answers |
| 0x24 | CREG_RD | - | {16'h0, value} | v3; read one core register. error if nothing answers |

Commands other than NOP/ID/STATUS/INFO sent while busy are refused (error=1).
Card writes (saves) use SD_WRBLK (v4).

### ER2 buffer window

A Shift-DR of 8*n bits moves n bytes, LSB first, starting at `ptr`, which
increments per byte. Out: the buffer bytes. In: written to the buffer only when
BUF_PTR set the write bit.

Parameter `SD` (2026-12-01, default 1): 0 builds the shell without its SD
engine, for a core whose own logic owns the card (DOSPGA). SPI_CFG, SPI_XFER,
SD_RDBLK and SD_WRBLK then answer error; the SD pins stay idle.

## Core-side ports

    rom_wr, rom_addr[23:0], rom_data[7:0] -> core; rom_ready <- core
        valid/ready byte stream for SD_RDBLK dest 1 and BUF_STREAM; address
        auto-increments. Each core maps this address space as it likes.
    core_ctrl[23:0] -> core
        bit 0 = hold the core in reset (by convention; set while loading a ROM).
        other bits are core-specific (mapper, ROM size, ...).
    core_status[15:0], core_info[31:0] <- core   (free for the core to report)
    menu_req <- core   (level or pulse; latched as the menu-request flag)

## Core IDs

| id | core |
|---|---|
| 0x01 | tangLoader menu (fabric/menu) |
| 0x02 | NES (tangLoaderNES) |
| 0x03 | Atari 2600 (reserved, own repo) |
| 0x04 | CoCo 2 (reserved, own repo) |
| 0x05 | DOSPGA (../JSJ-DOSPGA-1.0, gowin/rtl/gw_tl_link.v; started without a file) |
| 0x06 | Pac-Man board, arcade (../tangCade pacman/; MAME zips, docs/CORE_PROTOCOL.md "Arcade sets") |
| 0x07 | Galaga board, arcade (../tangCade galaga/; MAME zips, as 0x06) |
| 0x08 | Dig Dug board, arcade (../tangCade digdug/; MAME zips, as 0x06) |
| 0x09 | Arkanoid board, arcade (../tangCade arkanoid/; MAME zips, as 0x06) |
| 0xF0 | shell test (fabric/shelltest) |
| 0xF1 | display-mode test (tangLoaderAtari2600 experiments/vmode; core_info = {H total, V total}) |

New cores: docs/CORE_PROTOCOL.md. Register the id here before the first build.

## Return to the loader

The core (normally its USB input block) raises `menu_req` on the agreed combo.
The MCU polls STATUS a few times a second while a game runs, and loads the menu
core when the flag is set. A button on the MCU is the fallback for cores that
hang or have no shell.

## Card layout

DOSPGA's card: MBR, one active FAT32 partition (8 GB, 32 KB clusters, FreeDOS +
DOSLFN). Per-core folders (`\NES`, ...) live there. Larger cards can add a second
FAT32 partition for ROMs; DOS sees it as D:. ESP-IDF's FatFs has exFAT compiled
out, so ROM partitions must be FAT32. The MCU mounts partitions by number.

v1 firmware is read-only on the card.
