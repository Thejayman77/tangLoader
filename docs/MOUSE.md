# USB mouse input

Status: built and in use (boot mice through the fabric; Arkanoid's spinner and
DOSPGA). The design record below is the 2026-12-05 proposal as revised after
Codex's review; implementation notes follow it, and receiver roles and slot
priority are under "Composite receiver roles" and docs/USB.md "Not in use".
Codex's answers:
- accumulate in the fabric, independently of how often the core samples:
  yes;
- per-player counters: yes, with the case of several mice on one player
  defined (below);
- boot protocol first: yes, checking that SET_PROTOCOL succeeds and that
  reports are long enough. Descriptor parsing comes only if the test receiver
  needs it.

**First user:** tangCade's Arkanoid core. It was decided (2026-12-04) that the
mouse is the spinner from the start, since pad control of the paddle is no
good for that game. **Scope: the tested mouse first** (the Logitech receiver used for testing),
as a USB boot-protocol mouse. Wider support only once Arkanoid plays.

The requirements come from tangCade `arkanoid/docs/DESIGN.md` ("The
spinner"): movement accounting, sensitivity with a remainder, pause and the
in-game menu, reconnects, the buttons.

## What exists (docs/USB.md)

- The fabric polls each set-up slot's interrupt IN endpoint itself and maps
  each new report to a pad word (16 entries) and, since 2026-12-01, to
  analog-stick axes (per-slot axis entries at +0x10-0x17: a byte index,
  signed, invert).
- The S3 judges every HID interface. Boot keyboards, HID gamepads and
  XInput pads get a slot; **boot mice are skipped** today.

## The proposal

### S3 (main/usb.c)

- A boot-protocol mouse interface (class 3, subclass 1, protocol 2) gets a
  poll slot.
- The S3 sends SET_PROTOCOL (boot), and the mouse is set up only if that
  request succeeds (it is logged either way). The report is then the boot
  layout, whatever the device's own descriptor says:
  - byte 0 the buttons (bit 0 left, bit 1 right, bit 2 middle);
  - byte 1 X, signed 8 bits;
  - byte 2 Y, signed 8 bits.

  The test receiver is the first check that it honours SET_PROTOCOL; if it
  doesn't, its report descriptor is parsed as for the sticks.
- The slot is marked **mouse** (a new bit beside the keyboard bit, +0x00
  bit 3).
- Its map entries are written so that the left button is A and the right
  button is B. The Controllers screen shows and remaps them as for any pad.
- It goes to a player as pads do: the first mouse to player 1.

### Fabric (tl_usb, tl_usb_port)

- **Relative X, accumulated where the reports arrive.** For each report
  accepted on a mouse slot, its X byte (signed) is added to a 16-bit
  counter of that slot's player: `mouse1` / `mouse2`. The add happens once
  per accepted report, in the fabric's own clock, at the point the report
  is accepted. So no report is counted twice and none is skipped, whatever
  the core does.
- **A report shorter than 3 bytes adds nothing** (and the fabric counts
  it, for the S3's log).
- **Several mice on one player are combined deliberately:** every mouse
  slot on that player adds into the same counter, as two mice on one
  table would move one spinner. The S3 gives mice players as it gives pads
  (the first to player 1), so this only happens if the user puts two on
  one player.
- The counter **wraps** (16 bits) and is never reset by the core. The core
  works in differences, so a wrapped value is still exact, as long as the
  core takes a new value at least once per 32,767 counts. At 8 bits a
  report and a report a millisecond that is over a quarter of a second, and
  a core reads every frame.
- **A generation number per player** (8 bits, `mgen1` / `mgen2`). It
  changes on any change to that player's set of mouse slots:
  - a mouse set up or detached;
  - a slot enabled or disabled;
  - a slot moved to or from the player.

  A short disconnect and reconnect between two of the core's samples can't
  be missed: the generation differs even when `mouse_ok` looks the same at
  both samples. `mouse_ok` (a mouse slot on the player has had a report
  accepted since its generation began) says whether there is anything to
  follow.
- **The crossing is a coherent snapshot**, not the pads' crossing (that
  one synchronises a toggle and then samples the live source, which is
  fine for pad words but not for a counter that may change meanwhile):
  - the core toggles a request;
  - the fabric (synchronised) copies `{mgen, mouse_ok, mouse}` of both
    players into a holding register and toggles an acknowledge;
  - the core (synchronised) copies the holding register, which doesn't
    change until the next request, and toggles the next request at once.

  Intermediate values may be skipped (movement is cumulative). The latest
  always arrives, also after movement stops, because the requests never
  stop.
- Y is not used now (Arkanoid's spinner is X only); the field is there for
  later.
- Feature bit 5 at 0x00D: older fabrics read 0, and the S3 then sets up no
  mouse slot.
- Buttons go through the existing map entries into the pad word, so a
  core's fire is the pad's A, mouse or pad alike.

### Core side (Arkanoid; tangCade)

- At each machine frame the core takes `d = mouse1 - last` (16 bits,
  signed) and sets `last = mouse1`.
- `d` is scaled by a sensitivity (a core option) with a fractional
  remainder kept between frames, so slow movement still counts. The whole
  part is added to the 8-bit spinner count, which wraps as the board's
  counter does. Negative movement and reversals go through the same
  signed arithmetic; the remainder keeps its sign.
- **A new baseline** (`last = mouse1`, the remainder cleared, nothing
  added) whenever:
  - the generation differs from the one last seen;
  - `mouse_ok` is low;
  - pause or the in-game menu is on;
  - **when play resumes**, from a fresh snapshot (Codex). A snapshot
    already in flight at the resume edge may predate movement the fabric
    accepted just before resuming, and baselining on it would let that
    movement through afterwards. So at the resume edge the core:
    1. marks any snapshot outstanding then as stale, and ignores its
       response;
    2. requests a fresh one;
    3. uses that response only to set the baseline (`last`), with the
       remainder cleared.

    Movement stays suppressed until that response has arrived. The cost
    is at most about two crossings' delay (well under a millisecond).

  **The limit of this:** it discards movement the fabric had accepted
  before the fresh snapshot was taken. It can't tell when, inside a mouse
  report that arrives after the resume, the physical movement happened:
  a report accepted after the fresh snapshot counts, even if the hand
  moved slightly before the resume.
- The pad spinner of the fit build stays only as a fit-build convenience.

## Built so far (2026-12-05): the fabric

- **`fabric/usb/tl_usb.v`:**
  - the mouse bit, slot +0x00 bit 3 (it reads back);
  - each accepted report of 3 bytes or more adds its byte 1 (signed) once
    to its player's counter, where the report's copy completes;
  - shorter reports add nothing and are counted (global 0x00F,
    saturating);
  - a generation per player, changing on a config write that touches a
    mouse slot (old or new player), on detach and on reset;
  - `mok1` / `mok2`;
  - feature bit 5 (0x00D now reads 0x3F).
- **`fabric/usb/tl_usb_port.v`:** the mice into the core's clock through
  `tl_snap`, the request/acknowledge snapshot (one request always in
  flight), with `mouse_stb` on each new snapshot.
- **Tests** (`fabric/usb/sim/run.sh`, both speeds; **all pass**):
  - the existing tests, unchanged except the feature byte;
  - the mouse:
    - +127, then -128 twice (wrapping below the start);
    - +9 / -5 alternating over 12 reports: the counter equals X times the
      accepted-report count, so each report counted exactly once;
    - the left button as A through the slot's map;
    - a 2-byte report adds nothing and is counted;
    - not ok before a first report;
    - a move to player 2 (both generations change, ok only after a
      report there);
    - disable (a new generation, not ok, reports ignored);
    - detach (not ok, both generations change);
  - `tl_snap` (`tb_snap.v`), 48 MHz to 57.6 MHz, the counter changing
    every clock: 14,592 snapshots, every one a value the counter really
    had, in order, and the final value arrives after it stops.
- **Faults caught:**
  - each report's X added twice: 4 mouse checks fail;
  - a direct copy across the clocks, torn as hardware can tear it (half
    from one source clock, half from the one before): snapshots that were
    never real values. RTL simulation never skews bits by itself, so the
    tear is modelled.
- **The cost to cores that don't use the mouse** (measured, Codex: not
  assumed): Dig Dug built with the fabric before and after this change,
  everything else the same. `tl_usb` gains 12 registers and 7 ALUs (the
  per-slot bits and the short count). Its LUTs went 1,302 to 1,291, within
  Gowin's run-to-run variation, and the whole design's logic 14,035 to
  13,851. The counters and `tl_snap` are removed when their outputs are
  unused.

## Built: the S3 (2026-12-05)

- **`main/usbclass.c` / `.h`** (new): `usb_iface_kind`, the kind of an
  interface by class, subclass and protocol; a boot mouse is
  `USB_KIND_MOUSE` only when the fabric has mice (feature bit 5), and is
  skipped as before otherwise. `usb_slot_cfg` gives the slot's
  configuration byte (bit 3 a mouse). `tools/usbclass_test.c`: 16 checks,
  PASS. That host test covers only the interface classification and the
  slot's configuration byte, not the enumeration or the SET_PROTOCOL
  exchange in `usb.c`.
- **`main/usb.c`:**
  - reads the feature byte before judging interfaces;
  - a boot mouse sends SET_PROTOCOL (boot) and is set up **only if that
    succeeds** (logged either way);
  - its map: left button A, right B;
  - players for mice as for pads (the first to player 1);
  - the configuration byte from `usb_slot_cfg` everywhere it is written;
  - "Mouse" names and "+mouse" in the device summary.

  `idf.py build`: complete, no new warnings. Not tested anywhere yet: the
  enumeration and SET_PROTOCOL exchange, and how the test receiver answers
  it. Those are board-test items (the short-report case, fewer than 3
  bytes, is the fabric's and simulated).

## Built: Arkanoid's side (tangCade, 2026-12-05)

- **`arkanoid/src/ark_mouse.sv`:**
  - each snapshot is either a new baseline (a new generation, not ok,
    held) or a difference, scaled by the sensitivity with a remainder
    (truncated toward zero) and added to the 8-bit spinner count;
  - resuming marks the in-flight snapshot stale (dropped, also when it
    arrives on the resume clock) and takes the baseline from the next;
  - two stages: the decision and the scaled difference on the snapshot's
    clock, the add (with the remainder) on the next. In one clock it was
    the fit's worst pclk path (slack 0.26 ns, 58.5 MHz). Snapshots arrive
    tens of clocks apart, and the bench counts any that arrive with stage 2
    pending (none). The rebuild: pclk 78.7 MHz, 0 setup and 0 hold
    violations (tangCade arkanoid/docs/VIDEO_FETCH.md).
- **`arkanoid_top`:**
  - player 1's mouse is the spinner, held by pause and the in-game menu;
  - a Spinner speed option (Auto 1:1, 1/4, 1/2, 2x), in sixteenths: 16,
    4, 8, 32. The sensitivity input is 6 bits, so 2x is exactly 32 (it was
    5 bits and 31/16 until Codex's review);
  - the pad's left and right still add, as a fit-build convenience.
- **`arkanoid/sim/mouse`** (through the real `tl_snap`, 48 to 57.6 MHz):
  **PASS**, 99 checks (19 directed, 80 resume sweeps; an earlier count
  of 100 was a hard-coded figure, the bench then ran 96, and it now
  counts them):
  - +50, -80 (wrapping), reversals;
  - the remainder at a quarter count, both signs, cancelling;
  - 2x: +100, -40 and reversals netting +6, exact (31/16 would give 96,
    -40, +6);
  - movement while held ignored, also after resuming;
  - **a jump accepted 0-59 core clocks before resuming, a snapshot in
    flight**: never counted;
  - **a resume on the clock a snapshot arrives** (20 times): never
    counted;
  - a new generation with the counter jumped: a baseline;
  - not ok: ignored.
- **Faults:**
  - no stale drop: the jumps count (caught);
  - the division rounding toward minus infinity: caught;
  - the sensitivity cut to 5 bits (2x becomes 0): caught;
  - the remainder never kept: caught;
  - stage 2 never run: caught.
  All rerun after the two-stage change.
  - Held snapshots ignored, not baselined, still passes. That fault is
    equivalent: every resume discards and re-baselines anyway, so the
    held branch is a second protection, not a separate behaviour.
  - A bench race was found and fixed: `hold` driven by a blocking
    assignment on the sampling edge. It is now a register, as the core's.
- **The fit with the mouse:** see tangCade `arkanoid/docs/VIDEO_FETCH.md`.
- **Core id 0x09** registered in docs/SHELL.md.
- **Next:** the board, with the test receiver. Checks for the first session
  (Codex):
  1. the TV locks to the 1479 x 658 mode, and the receiver enters boot
     protocol (the S3 log);
  2. direction, slow movement, fast sweeps, and each Spinner speed;
  3. moving during the menu: no paddle jump on resume;
  4. unplug and reconnect: no jump; the buttons and Exit still work.

## Tests to come

- **Fabric sim** (fabric/usb/sim, a behavioural device):
  - boot mouse reports with X = +127, -128, 0;
  - many reports between two core reads;
  - a report while the crossing is busy (no double count, none lost);
  - the counter wrapping;
  - `mouse_ok` on the first report, off on detach, disable and a move;
  - the buttons into the pad word;
  - a keyboard and a mouse on one device.
- **S3 host test:** classification of a boot mouse interface (and of a
  mouse inside a composite device), with SET_PROTOCOL sent.
- **Fabric sim, the crossing:** the counter changing on every clk48 clock
  while snapshots are taken (each snapshot must be a value the counter
  really had); movement stopping (the final value arrives); a
  disconnect and reconnect between two core samples (the generation
  changes).
- **Core sim** (tangCade): positive, negative and reversing movement; the
  remainder; pause and menu, with a resume in mid-frame (nothing from
  before the resume edge counts); **movement accepted immediately before
  the resume while a snapshot is in flight** (it must not count: the
  in-flight snapshot is stale, and the baseline comes from the fresh one);
  a generation change with `mouse_ok` unchanged; several mice on one
  player.
- **Board:** the test receiver, Arkanoid's paddle.

## Questions for review

1. Accumulate in the fabric (proposed) or in the S3? The fabric sees every
   report as it is accepted, and the S3 isn't in the input path, so the
   fabric is where no report can be lost.
2. A 16-bit counter per player (proposed), or per slot?
3. Boot protocol by SET_PROTOCOL (proposed), or report-descriptor parsing
   from the start?

## Composite receiver roles (December 5 board fix)

The first full setup exhausted the four poll slots: both wireless receivers
advertised a keyboard and a mouse, leaving no slot for the NVIDIA pad.
The loader now filters interfaces before slot allocation using a persistent
role mask per VID:PID. Default is all roles, retaining previous behavior.
This is user configuration, not a hardcoded device quirk.

Console commands (VID/PID in hexadecimal):

```
usb roles 045e 0745 mouse
usb roles 046d c534 keyboard
usb roles 045e 0745
usb roles 046d c534 all
```

The last command restores automatic/all-interface use for that model.
Allowed settings are `all`, `keyboard`, `mouse`, `pad`, and `none`. The
mask is stored in NVS (`tl`, key `rVVVVPPPP`), survives reboots/core changes,
and applies to every receiver of that model. A successful change restarts
USB setup. A failed NVS write/commit is reported and does not request a
restart. The web page sets the same mask (Board tab, Controllers section;
POST /api/usb set=VVVVPPPP:R[,...], every change then one USB restart); the
console command remains. Since 2026-12-08 a gamepad or keyboard also takes a
mouse's slot when all four are full (docs/USB.md "Not in use"), so this
setting is needed only to choose which receiver's mouse or keyboard stays.

The tested Microsoft receiver 045e:0745 is the mouse; the Logitech 046d:c534 is
the keyboard. These selections leave one slot each for mouse, keyboard,
and NVIDIA controller. The host test checks role filtering in both device
orders and default/disabled roles; real enumeration is checked on the board.
