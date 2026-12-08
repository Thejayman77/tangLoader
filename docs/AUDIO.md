# tangLoader audio

## Master volume (fabric/audio)

Every core that makes sound hands signed 16-bit samples (clk48 domain) to
`tl_audio_out`, which applies the master volume and drives I2S to the external
MAX98357A (BCLK 3 MHz, 46.875 kHz frames; `gw_i2s_tx` from JSJ-DOSPGA-1.0).

- Level 0..31: 0 mute, otherwise (level - 24) x 2 dB. 24 = unity (the core's
  own loudness), 31 = +14 dB (clipped), 1 = -46 dB.
- The applied level ramps one step per 1 ms, so changes do not click.
- Register (shell core register port, `tl_audio_ctl`): 0x800 level (rw),
  0x801 [0] mute (rw). Power-up level 18 (-12 dB) until the S3 writes.
- Simulation: `fabric/audio/sim/run.sh` (platform hotkey, register, unity/clip/-24 dB).

## Controls

No volume hotkeys (removed 2026-11-23). Volume is set from the in-game menu
(docs/OSD.md: Volume, Left/Right), the main menu (Settings > Volume on the
home screen, docs/LIBRARY.md: Left/Right, held repeats; the menu core itself is silent, so the
level shows as a number and dB) or the web page. One master level for every
core; no per-core trim (2026-11-25: easy enough to change on the fly).

## S3

`main/volume.c`: the level is saved in NVS (default 18), written to each core
that has register 0x800 when it starts, and read back once a second. Web: slider on the page, `GET /api/volume`,
`POST /api/volume?level=N`. Console: `volume [0-31]`. Menu keys from the web
or console: `POST /api/menu?key=left|right`, `menu left|right`.

## Cores

- NES (tangLoaderNES `jsj/tl_nes`): `nes_audio_i2s` with `TL_AUDIO` uses
  `tl_audio_out`; its own fixed gain_shift 1 stays as the core's trim.
- Menu: no audio.
- DOSPGA (2026-12-01): tl_audio_ctl at 0x800, but its own I2S path. Its mix
  is 18 bits wide, so `fabric/audio/tl_audio_gain.v` (the same Q8 table as
  tl_audio_out; `sim/check_gain.sh` compares them) multiplies it in the core
  together with its +12 dB trim, and the result is clipped once. Same 1 ms
  ramp; ramps to silence while paused. Its old port 0xEC / VOLS.COM shift
  still works as extra attenuation.

Later: rotary knob on the front panel (with the LCD front panel, much later).
