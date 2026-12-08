# Clock qualification and input reset

Arkanoid, Pac-Man, Galaga, Dig Dug, CoCo and Atari use this startup sequence.
The menu, NES and DOSPGA have not yet been migrated. This is a staged
rollout; arcade results do not establish whole-platform coverage.

## Startup contract

`fabric/reset/tl_reset.v` supplies two helpers:

- `tl_pll_qualify`: `QUALIFY_CYCLES=54000` is at least 2 ms on the board's
  independent 27 MHz reference. Raw PLL LOCK going low asynchronously clears
  synchronization, count and ready, including a low pulse between reference
  edges. Lock high passes a three-stage synchronizer before counting. All
  qualification state initializes to zero; no PLL clock drives this block.
- `tl_domain_reset`: assertion is asynchronous, including when the destination
  clock is stopped. Release passes a three-stage destination-clock pipeline,
  followed by `HOLD_CYCLES` destination edges. The counter's reset release is
  synchronized as well. The output starts asserted.

Each migrated arcade, CoCo and Atari gate CLKDIV with qualified ready, holds pixel reset for 256 additional
pixel edges, then releases USB reset through its own 48 MHz synchronizer. A loss
of lock reasserts both resets and restarts the entire qualification sequence.
It no longer gates `menu_req` at the shell input.

This implements the lock qualification requirement in Gowin UG286, section 5.1
rPLL port notes: <https://cdn.gowinsemi.com.cn/UG286E.pdf>. The vendor warns about
LOCK glitches during acquisition. This is not a measurement of the board's
physical startup waveform.

## Input path

For migrated cores, set `RESETTABLE=1` and wire the qualified core-domain reset
to `tl_usb_port.rst`, `tl_hotkeys.rst` and `tl_shell.rst`; wire the qualified USB
reset to `tl_usb_port.rst48`. The two resets must belong to the same coordinated
startup/recovery sequence. They may release on different clock edges.

The USB block clears pad words, joystick words, axes and publication strobe
asynchronously. Slot pads/report lengths and press history clear while the USB
engine is in reset. The port resets both sides of register traffic, pad and
keyboard toggles, receiving synchronizers, captured data, and mouse snapshots.
A reset cannot leave a source toggle at one and a receiving history at zero.
Hotkey edge history, hold counter and request pulse reset explicitly. The shell's
menu latch resets explicitly; this port does not reset all shell/SD state.

`RESETTABLE=0` preserves the old interface behavior for callers not yet migrated;
its new reset input is ignored. This is a migration compatibility option, not
the recommended wiring for a new core. `tl_snap` similarly supports coordinated
source and destination resets when enabled. The USB engine's pad-reset correction
also applies to legacy callers whenever their existing `rst48` asserts.

## Checks

`zsh fabric/reset/sim/run.sh` checks real 2 ms qualification, interrupted lock
windows, a short low pulse between reference edges, reset with both clocks
stopped, a reset with an odd handoff toggle, and Home/F12/Select+Start delivery
through the real hotkey and shell menu-latch logic after reset.

Also run `zsh fabric/usb/sim/run.sh` and `zsh fabric/audio/sim/run.sh` for existing
USB behavior and legacy hotkey/audio behavior. Hardware checks use the original
failing binary as a comparison, separate probe placements with USB enumeration
withheld, and then the normal image with real inputs enabled. A changed build
without the popup alone is insufficient evidence of startup correctness.

NES installed build (2026-12-07, controlled exit/menu check passed) qualifies both its
machine and video PLL locks together from 27 MHz, with separate machine,
fabric, pixel and USB domain resets. Its video release handshake and
secondary pad synchronizers also reset. See tangLoaderNES/jsj/NATIVE_VIDEO.md
and release/audit/nes-native-reset-20261207.json.
