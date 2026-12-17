# Onboard BL616 (Tang Nano 20K)

The BL616 drives the FPGA's TCK/TMS/TDI low whenever it runs. `release_jtag/`
is a tiny app for flash address 0x40000. Sipeed's Partner firmware at 0x0 starts
it when no PC USB host is present at power-up, and it sets those pins as inputs
so the C3 can own JTAG.

`usb_jtag/` is the USB-JTAG bridge that replaces it in the same slot, so the
controller can reach the FPGA over the Nano's USB-C. See `usb_jtag/README.md`.

## Toolchain

- Bouffalo SDK v2.3.16 in `~/bouffalo/bouffalo_sdk`.
- T-Head toolchain in `~/bouffalo/toolchain_gcc_t-head_macos`. It is x86_64 and runs under Rosetta.

```sh
export PATH=~/bouffalo/toolchain_gcc_t-head_macos/bin:$PATH
make -C bl616/release_jtag CHIP=bl616 BOARD=bl616dk
```

## Flashing

Every BLFlashCommand run needs a fresh entry into ROM download mode: hold
UPDATE (the button next to HDMI) while plugging in the Nano's USB. The BL616
then appears as "Bouffalo CDC DEMO". Below, `BLFlashCommand` is the tool from
the Bouffalo SDK (`BLFlashCommand-macos` on a Mac).

1. Back up the whole flash first. The tool prints the detected size when it
   connects ("The flash size is 0x00400000"); read that whole size. On the
   reference unit it is 4 MiB, with data beyond 1 MiB (at 0x200000), so a
   1 MiB read is not a full backup:

       BLFlashCommand --interface=uart --baudrate=2000000 --port=<port> --chipname=bl616 \
         --flash --read --start=0x0 --len=0x400000 --file=bl616-full-1.bin

   Read it a second time (bl616-full-2.bin, new download-mode entry) and keep
   it only if the two files are identical.
2. Write the stub. From the release pack's root:
   `--config=firmware/bl616/flash_prog_cfg.ini`; from this source tree after
   `make`: `--config=bl616/release_jtag/flash_prog_cfg.ini`. The configuration
   erases and programs only its own section at 0x40000; Partner at 0x0 is not
   touched.

## Restore

- Full restore from your own backup: write the whole dump back at 0x0
  (`--flash --write --start=0x0 --file=bl616-full-1.bin`), then read the
  whole flash again and compare it with the backup.
- Only the stub slot: write that region of your backup back at 0x40000 (or
  erase 0x40000-0x4DFFF with `--flash --erase --start=0x40000 --len=0xE000`
  for a board as it left the factory, with no stub).
- Without your own backup, vendor images: the factory "20K's FRIEND" images,
  plain and encrypted, in MiSTle-Dev/FPGA-Companion `src/bl616/friend_20k/`;
  Partner v1.4.36 as the FPGA-Companion release asset
  `bl616_fpga_partner_nano20k.bin` (sha256 bc5b1f73...3203, identical for
  3921 and 3923). These restore the vendor firmware at 0x0, not any other
  data your board had.
