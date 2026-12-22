# USB-JTAG through the Nano's BL616 (V2 research, bench stage)

Goal: the controller reaches the FPGA over the Nano 20K's own USB-C instead of
four JTAG wires soldered to TP2-TP5. Status and results: ROADMAP.txt (V2,
"USB instead of JTAG wires").

## Chain

    controller USB host -> Nano USB-C -> BL616 app at flash 0x40000 -> FPGA JTAG

- Sipeed's Partner firmware (BL616 flash 0x0, encrypted, untouched) runs our
  app from 0x40000 when no USB host is active at power-up. The controller
  starts its host about 3 s after power-up (bench P4: `d 3000`).
- One power rail feeds both boards. The Nano's USB-C VBUS goes straight to its
  +5V through fuse FU1, so a host port that supplies VBUS must be the Nano's
  only supply.
- BL616 app: `bl616/usb_jtag` (no RTOS, lean clock init, 49,948 bytes in the v8 bench build).
  The factory Partner does not start images of about 76 KB or more; keep it
  small.

## USB device

- VID:PID 4A53:544C ("JS" "TL", self-chosen). The controller does not rely
  on it: it accepts a device whose interface 0 is vendor-specific with bulk
  OUT 0x01 and bulk IN 0x82 and that answers PING with "TLB1" and a
  compatible INFO. Older bench bridges (1209:0001) are accepted the same way. Vendor interface 0, bulk OUT 0x01, bulk IN 0x82 (the BL616 driver
  shares one FIFO per endpoint number, so the two directions use different
  numbers). 512-byte packets at high speed, 64 at full speed.

## Protocol v8

A batch is `length(2, LE)` followed by that many op bytes, at most 4096 bytes
in all. The host never sends a whole number of packets (it pads with a NOP),
so every transfer ends with a short packet. The device collects packets until
the batch is complete, runs the ops in order and answers with one IN transfer:
`status(1)` (0 = ok, else the op code that failed; 0xFE = bad length) followed
by the captured bytes of the ops that capture, in order.

| Op | Name | Arguments | Reply |
|---|---|---|---|
| 0x00 | NOP | - | - |
| 0x01 | PING | - | "TLB1" + uptime ms (4) |
| 0x02 | RESET | - | - (Test-Logic-Reset, then Run-Test/Idle) |
| 0x03 | IR | bits(1) value(4) | - |
| 0x04 | DR32 | bits(1) value(4) | captured (4) |
| 0x05 | IDLE | count(2) | - |
| 0x06 | STREAM_BEGIN | - | - (RTI -> Shift-DR) |
| 0x07 | STREAM | flags(1: bit0 last) len(2) data | - (MSB first; last exits to RTI) |
| 0x08 | XFER_EXIT2 | flags(1: bit0 capture, bit1 continuation, bit2 more follows) len(2) data | len bytes if captured |
| 0x09 | SCAN_FAST | flags(1: bit0 capture, bit1 tx present) bits(2) [tx] | (bits+7)/8 if captured |
| 0x0A | SET_DELAY | count(2) | - (stream/TAP phase delay; 0 = fastest) |
| 0x0B | SET_USER_NS | ns(2) | - (shell scan phase, >= 50) |
| 0x0C | RELEASE | - | - (JTAG lines to inputs) |
| 0x0D | ATTACH | - | - (drive TCK/TMS/TDI) |
| 0x0E | INFO | - | version, buffer, delay, cycles/us, attached + releases<<8, uptime ms (4 each) |
| 0x0F | SHELL_CMD | word(4) timeout ms(2) | response(4) polls(4) |
| 0x10 | SPEED | 1 full / 0 high | - (re-attaches about 20 ms later) |
| 0x11 | SD_CMD | cmd(1) arg(4) crc(1) | R1(2, signed) fault(1) |
| 0x12 | SD_READ | card address(4) | R1(2) SD_RDBLK response(4) fault(1) ok(1) data(512) |
| 0x13 | SHELL_REPEAT | word(4) count(2) timeout ms(2) | done(2) last response(4) fault(1) |
| 0x14 | STATS | - | batches, OUT callbacks, runtime in µs, replies waiting for IN, reserved (4 each, read and clear) |
| 0x15 | PACKED_STREAM | last(1), expanded length(2), encoded length(2), tokens | - (same JTAG bit order and exit as STREAM) |

PACKED_STREAM accepts up to 4096 expanded bytes per op. Tokens 0–127 precede
1–128 literal bytes. Tokens 128–191 encode 3–66 zero bytes and 192–255 encode
3–66 FF bytes. The bridge checks token boundaries and expanded length before
clocking the op. Hosts negotiate via INFO and use STREAM for older bridges,
nonzero phase delays, and chunks that would cost more to encode.

Ops other than NOP, PING, INFO, ATTACH, RELEASE, SET_DELAY, SET_USER_NS and SPEED need
ATTACH first. The ops are the primitives of `main/jtag.h`; the host transport
(`experiments/p4_usbhost/main/usbjtag.c`) implements jtag.h on them, so the
S3 firmware's `gowin.c` and `shell.c` run unchanged. Every edge of a shell
scan (SCAN_FAST, SHELL_CMD) honors SET_USER_NS: the shell filters TCK in the
fabric.

One SPI pass-through transaction may span several XFER_EXIT2 pieces and
batches (the flash reader's 4,101-byte reads): only the first enters through
Exit2-DR, only the last leaves; in between the TAP waits in Shift-DR.

v4 ops run main/sd.c's sequences next to the FPGA: SD_CMD is sd_cmd() (frame
through SH_SPI_XFER, R1 polling), SD_READ is CMD17 + SD_RDBLK + the 512-byte
buffer read, SHELL_REPEAT runs one shell command up to count times (sd_stream's
per-block SD_RDBLK). "fault" means a shell op stayed busy or answered for
another op (shell.c's session fault). The host reaches them through
`jtag_accel()` (main/jtag.h); direct JTAG returns NULL and keeps the plain
sequences.

The device has two receive and two reply buffers: the host may keep two
capture-free batches in flight (bitstream pieces), so USB transfer overlaps
the BL616's JTAG work.

## Recovery

- BL616: a USB bus reset, disconnect or suspend releases driven JTAG lines and
  drops a half-received batch (INFO counts these releases).
- Host transport: a failed batch makes the link sticky-failed until the next
  open or an explicit clear; later batches are not sent and capture buffers
  get 0x00, never stale data. A timed-out transfer is halted and flushed
  before the endpoint is used again.
