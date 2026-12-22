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

## Output selection

Loader Settings and the web header save a single output preference on the controller.
Speaker is the default. HDMI routes game audio to the display, and Both enables the
speaker and display together. A compatible game also offers Audio output in its OSD.
Older games keep their existing audio path. The menu core is silent.

Build NES, Atari 2600, CoCo 2, Pac-Man, Dig Dug, Arkanoid or Galaga with
`HDMI_AUDIO=1` to include output switching during play. The six mono cores
added after NES use `tl_hdmi_inputs` with the existing raster latency and
send post-volume PCM to both display channels. The packet sources under
`fabric/video/hdmi` come from the NESTang copy of hdl-util/hdmi and carry
the included MIT license. DOSPGA uses its existing I2S path. Register 0x802
reads 0xA8 OR the active output mask (1 speaker, 2 HDMI, 3 both). Writing that mask
selects the output. The controller checks the signature before writing. With seamless switching enabled (the default), the HDMI stream stays active in all three modes.
Speaker mode sends silent samples to the display so switching outputs keeps the video timing and packet stream continuous.

`POST /api/volume?output=HDMI` saves a preference. `GET /api/volume` includes
`output` (saved choice), `routing` (running core supports selection), and
`active_output` (last confirmed register value, empty until known).

The web Board tab's **Seamless audio switching** checkbox selects how Speaker
is sent to the display. Off uses plain DVI in Speaker mode; HDMI and Both
always send HDMI with audio. All three output choices remain available.
The controller saves the preference independently of the route. Register
0x803 reads 0xD0 (seamless) or 0xD1 (DVI in Speaker); bit 0 is writable.
Older cores keep their original behavior. POST /api/volume?seamless=0 or 1
changes the preference. GET reports seamless, switchable (core capability)
and active_seamless (1 on, 0 off, -1 unconfirmed).
