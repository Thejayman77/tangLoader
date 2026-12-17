# usb_jtag: USB-JTAG bridge for the Tang Nano 20K's BL616

This is a small open-source firmware for the BL616 microcontroller that is
already on every Sipeed Tang Nano 20K. It turns the Nano's own USB-C port into
a JTAG link to the board's FPGA. With it, the tangLoader controller (an
ESP32-S3 acting as USB host) can load cores, program the FPGA's flash and run
its shell commands over one USB cable instead of four JTAG wires soldered to
the board.

Status: bench-tested on a P4 USB host. Qualification on the S3 is part of the
tangLoader V2 release. Until a dedicated USB product ID is assigned, the
firmware uses the pid.codes test ID 1209:0001. It is not a release build.

## How it fits

    tangLoader controller (USB host) -> Nano USB-C -> BL616 (this app) -> FPGA JTAG

- Sipeed's Partner firmware stays at BL616 flash 0x0, untouched. It starts this
  app from 0x40000 when no PC USB host is present at power-up, as it does for
  `release_jtag/`. This app replaces `release_jtag/` in that slot.
- The controller recognizes the bridge by its USB vendor and product ID. That is
  why the bridge needs one fixed ID shared by every installation.
- When the USB link resets, disconnects or suspends, the BL616 releases the
  JTAG lines.

## USB device

- One vendor-specific interface (0) with bulk OUT 0x01 and bulk IN 0x82.
  Packets are 512 bytes at high speed and 64 bytes at full speed.
- Protocol v8: the host sends a batch (a 2-byte little-endian length, then up
  to 4096 bytes of ops). The bridge runs the ops in order and answers with a
  status byte plus any captured bytes.
- The ops cover JTAG TAP control (IR and DR scans, idle, streaming with an
  optional run-length packing for bitstreams), Gowin shell commands, SD-card
  commands run next to the FPGA, and housekeeping (ping, info, speed, stats).
- `main/usbjtag_stream.h` holds the shared packing format, used by this
  firmware and by the controller.

## Build

Use the Bouffalo SDK and T-Head toolchain listed in `../README.md`.

```sh
export PATH=~/bouffalo/toolchain_gcc_t-head_macos/bin:$PATH
make -C bl616/usb_jtag CHIP=bl616 BOARD=bl616dk
```

The output is `build/build_out/usb_jtag_bl616.bin`. It must stay well under
about 76 KB, because Partner does not start larger images.

## Install and restore

Follow `../README.md`. Back up the whole BL616 flash first, then write with
`--config=bl616/usb_jtag/flash_prog_cfg.ini`. That writes only the 0x40000
slot. The restore steps there apply unchanged.

## License

GPL-3.0, like the rest of tangLoader (see `LICENSE` at the repository root).
The firmware links the Bouffalo SDK and its CherryUSB stack (Apache-2.0) and
the toolchain's newlib-nano and libgcc runtime.
