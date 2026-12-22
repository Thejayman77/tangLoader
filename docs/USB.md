# tangLoader USB input block

## DOSPGA gamepad menu and exit

Jay confirmed the gamepad can open the DOS menu and return to the
loader (December 17, 2026). Use the pad in the loader first. The S3
remembers the player 1 pad setup and programs the DOSPGA pad block
when the core loads. DOSPGA runs its own USB host. The block provides
menu navigation as well as the DOS joystick port. See main/usb.c
(dpad_remember and dpad_program), commits b1b7697 and 8bd9eae, and
JSJ-DOSPGA-1.0/gowin/rtl/gw_dos_pad.v.

## Hardware

One USB port on the FPGA (DOSPGA rig: D+ pin 27, D- pin 28, 22-33 ohm series,
22k pulldowns). Full speed and low speed. One full-speed hub is supported. See the hub limits below.

## Split

- **Fabric** (`fabric/usb/tl_usb.v`, `tl_usb_port.v`): SOF (FS) or keep-alive
  (LS) every 1 ms; single SETUP/OUT/IN transactions on request; once set up,
  polls the device's interrupt IN endpoint by itself (data toggles, report ID
  filter) and maps each new report to a 16-bit pad word with a 16-entry table.
  The core reads the pad word directly; the MCU is not in the input path.
- **MCU** (`main/usb.c`): attach and speed detection, bus reset, enumeration
  (control transfers from single transactions, USB three-strikes retry),
  interface choice (HID gamepad/keyboard, XInput), HID report descriptor parsing,
  mapping table (VID:PID quirks), poller start, detach.

Engine: ultraembedded `usbh_sie` + `usb_fs_phy` from JSJ-DOSPGA-1.0 with a clock
enable added by `tools/add_ce.py`: every 48 MHz clock for full speed, every 8th
for low speed, D+/D- swapped for low speed (logic only; the wiring is the same).
Simulation: `fabric/usb/sim/run.sh` (host against a behavioural device on a
second PHY, both speeds).

## Pad word

| bit | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| | up | down | left | right | A | B | X | Y | L | R | select | start | L2 | R2 | home | spare |

Menu core: `core_info[31:16]`.

## Raw keyboard report

For machines with a keyboard (the CoCo). `tl_usb_port` outputs `kbd[63:0]`
and a `kbd_stb` pulse, in the core's clock: the newest 8-byte boot report
from any slot marked keyboard (+0x00 bit 2, which the S3 sets for boot
keyboards): `[7:0]` modifiers, `[15:8]` reserved, `[63:16]` up to six key
codes (HID usage page 7), byte 2 in `[23:16]`.

- With more than one keyboard, the newest report wins.
- The too-many-keys report (key codes 0x01) is dropped: the last good
  report stays.
- Cleared to no keys on a detach, and when the slot it came from is turned
  off or loses its keyboard bit.
- Keyboards still make pad bits too. A core that has the report decides
  what it uses. Hiding keys while the in-game menu is open is up to the
  core, as with the pads.
- Older S3 firmware never sets bit 2, so `kbd` stays 0.

## Pads without keyboards

`tl_usb_port` also outputs `jpad1`/`jpad2`: the player pad words made the
same way as `pad1`/`pad2`, but leaving out slots marked keyboard (+0x00
bit 2). A machine whose joysticks must not move with the keyboard (the
CoCo) reads these. The hotkeys and the menu keep `pad1`/`pad2`, so a
keyboard still opens the menu. With older S3 firmware (bit 2 never set),
they equal `pad1`/`pad2`.

## Analog sticks (built 2026-12-01)

For cores whose joysticks are analog (the CoCo 2's JOYSTK reads 0-63).
Decided (design review): analog first; the existing digital pad
words and every saved map stay exactly as they are, and a core that wants
the sticks reads them alongside. An alternate per-core mapping (a stick
driving the directions in one core only) is a later, separate step.

**Contract: the core's view.** Per player, `jaxis1` / `jaxis2` (like
`jpad1`/`jpad2`: keyboard slots left out, crossed into the core's clock
with the pads, all bits together):
- `{dpad[3:0], lv, rv, LX, LY, RX, RY}`: the directions held by a control
  that isn't a stick axis, two validity bits (one per stick, left and
  right), and four 8-bit axes.
- `dpad` is [0] up [1] down [2] left [3] right, from map entries whose mode
  isn't an axis compare (modes 1, 2, 4, 5): the hat, buttons, keys. A
  direction that comes from a stick (a saved map, or the automatic
  fallback when a pad has no hat) is in the pad word but not here. So a
  core can let a D-pad override its analog value without the same stick,
  past its digital threshold, snapping the value to an end. The pad words
  don't change.
- Every axis in one convention: 0 = left / up, 128 = center, 255 = right /
  down, whatever the pad reports.
- A stick that isn't valid reads 128, 128. Validity is per stick, so a pad
  with a usable left stick and no right one has `lv` = 1, `rv` = 0.
- Valid needs data: a supported stick becomes valid only once a report
  has been accepted on the slot since its entries were written, and that
  report is long enough to hold both its axes' bytes. Before that it reads
  center.
- Valid goes to 0 and the axes to center on detach, when the slot is
  disabled, and when the slot moves to the other player (the old player's
  axes clear; the new player's come from it if it is that player's first
  eligible slot).
- With more than one pad on a player, each stick comes from the first
  enabled non-keyboard slot whose stick is valid. Positions are never
  averaged.

**Supported layouts (v1).** The S3 decides per axis from what it already
parses (main/usb.c: report ID, bit offset, width, logical range, usage). An
axis is supported only when:
- it is X/Y (left) or Z/Rz (right) on the Generic Desktop page, in the
  slot's report ID;
- it is byte-aligned and 8 or 16 bits wide (16 bits little-endian, as HID);
- its logical range is the field's full range: 0..255 or -128..127 (8
  bits), 0..65535 or -32768..32767 (16 bits). Then the value is its top
  byte (with the sign bit flipped when signed), exact.
- Anything else (a 10-bit axis in 16 bits, a partial range, a field
  crossing other fields, another report ID) is unsupported. That axis's
  stick is not valid; nothing is guessed, and user calibration is later.
- A stick is valid when both its axes are supported.
- XInput: the fixed layout, sticks at bytes 6-13, 16-bit signed, Y
  pointing up, so Y is inverted.
- HID's usual direction (X grows right, Y grows down) is the convention
  above. Inversion, when a layout needs it: 256 - v (and 255 for v = 0),
  so center stays at 128.
- The S3 logs each pad's result ("sticks: left 16-bit signed, right
  unsupported: 10 bits in 16"), so a layout is easy to check.

**Fabric (tl_usb).** Per slot, four axis entries at slot +0x10-0x17 (two
bytes each, LX LY RX RY): byte 0: bit 7 valid, bits 5-0 the top byte's
index; byte 1: bit 0 signed, bit 1 invert. The mapper reads them after the 16 map entries, from the
same last accepted report. Feature bit 4 at 0x00D: older fabrics read 0,
and the S3 then writes no axis entries. The entries are not part of the
saved map (`mVVVVPPPPI`): the S3 writes them from the descriptor whenever it
sets up a slot, so existing set-ups get their sticks with no change.

**Tests.**
- Fabric sim (fabric/usb/sim): each width and sign at both ends and
  center; inversion; an unsupported axis reads 128 and clears only its
  stick; not valid before the first report, nor with a report too short;
  `dpad` set by a hat entry and not by an axis entry mapped to the same
  direction; left valid with right unsupported; disable, detach and a move to
  the other player clear and center; two pads on one player take the first
  valid one. It instantiates tl_usb only, so the crossing into the core's
  clock in tl_usb_port (axes and validity copied with the pads, one
  handshake) is checked by reading, not simulated.
- S3 host test: classification of already-parsed fields: a Shield-like and
  an XInput layout, 8/16-bit signed/unsigned, a 10-bit axis in 16 bits, a
  partial range, not byte-aligned, past byte 63, a missing axis or stick,
  an axis listed twice. Report-ID filtering happens earlier, in the
  descriptor parser (fields of other report IDs never reach the
  classifier), and isn't covered by this test.
- Board: the set-up log for the Shield, then the CoCo's JOYSTK sweep.

**Built:**
- fabric/usb/tl_usb.v and tl_usb_port.v: the entries, the axis phase after
  the map's 16 entries, `dpad`, `jaxis1`/`jaxis2` crossed with the pads.
  fabric/usb/sim passes at both speeds with the cases above (and a remap
  with no new report staying not valid); mutants caught: inversion as
  255 - v, axis compares counted in `dpad`, no data requirement, no length
  check.
- main/padaxis.c (classification) and main/usb.c (`slot_start` writes the
  entries and logs them; zeros for keyboards). tools/padaxis_test.c: 10
  layouts. The NVIDIA Shield controller logs "sticks: left 16-bit unsigned,
  right 16-bit unsigned" (board, 2026-12-01), and the CoCo's JOYSTK
  follows the stick smoothly with the D-pad overriding per axis.

## Registers (shell core register port, 0x000-0x7FF)

| addr | r/w | meaning |
|---|---|---|
| 0x000 | r | status: [0] D+ [1] D- (raw, not while driving) [2] line not SE0 [3] detached (sticky) [4] poll on [5] low speed [6] engine busy |
| 0x001 | r | PHY line state |
| 0x002 | rw | control: [0] bus reset (SE0) [1] SOF/keep-alive [2] low speed [3] poll (master) |
| 0x003 | r / w | [7] done [3:0] result: 1 ok, 2 NAK, 3 STALL, 4 timeout, 5 CRC, 6 bad PID / write clears detached |
| 0x004 | r | bytes received (manual IN) |
| 0x005-7 | w | device address, endpoint, OUT/SETUP length (0..64) |
| 0x008 | w | start: [1:0] 0 SETUP, 1 OUT, 2 IN; [7] DATA1 |
| 0x009-A | r | frame number |
| 0x00B | r | response PID |
| 0x00C | r | first byte of the last poll report |
| 0x00D | r | features: [0] mapper mode 7 (whole-byte hats), [1] engine watchdog and clearable slot error counts, [2] slot +0x0B last error, [3] the raw keyboard report (slot +0x00 bit 2), [4] analog sticks (slot +0x10, jaxis1/jaxis2). Older blocks read 0; the MCU then writes mode-7 entries in the old exact-value form and does no error-rate recovery |
| 0x00E | r | engine watchdog resets (saturating at 255) |
| 0x020-3 | r | player 1 pad, player 2 pad |
| 0x024-5 | r | buttons pressed (rising edge, either player) since the last 0x024 read; reading 0x024 clears |
| 0x026-9 | r | press counts taken at that 0x024 read: 2 bits per button (bit n at [2n+1:2n]), saturating at 3. Older cores read 0 here; the S3 then uses the 0x024 bit as one press |
| 0x040-07F | w | OUT/SETUP data |
| 0x080-0BF | r | manual IN data |
| 0x0C0-0FF | r | poll staging buffer (debug) |
| 0x400 + 0x100*n | | poll slot n (0..3): |
| +0x00 | rw | [0] enable [1] player 2 (else player 1) [2] keyboard: its reports also become the raw keyboard report |
| +0x01-5 | rw | device address, endpoint, interval (frames), data toggle, report ID filter |
| +0x06-9 | r | reports accepted, errors (timeouts, CRC, STALL, bad PID; never NAK; saturating; a write to +0x07 clears it), last result, last report length |
| +0x0A | w | recompute this slot's pad |
| +0x0B | r | the last error's result code (STALL, timeout, CRC, bad PID; never NAK or ok) |
| +0x0C-D | r | slot pad |
| +0x10-17 | rw | analog stick entries LX LY RX RY, 2 bytes each: byte 0: bit 7 valid, bits 5-0 the top byte's index; byte 1: bit 0 signed, bit 1 invert (feature bit 4; "Analog sticks"). A write clears the slot's sticks until its next report |
| +0x40-7F | rw | map: 16 entries x 4 bytes, entry n -> pad bit n |
| +0x80-BF | r | last accepted report |

Map entry: [0] {valid, -, byte[5:0]}, [1] {invert, -, -, -, mode}, [2] param, [3] extra.
Modes: 0 bit `param`; 1 byte < param; 2 byte > param; 3 hat: nibble at shift
`param`, hit if value < 8 and bit `value` of `extra` is set; 4/5 signed < / >;
6 keycode `param` present in bytes byte..byte+extra-1 (boot keyboards); 7
whole-byte hat (SHIELD: positions 0-7, null 0x80): hit if byte < 8 and bit
`byte` of `extra` is set. A direction's mask holds its two diagonals too, so a
diagonal presses both directions. Stored set-ups from before mode 7 (exact
values: mode 1 "< 1", mode 6) are turned into mode 7 when they load.

## Recovery

- **Engine watchdog (fabric):** the PHY waits for an end of packet and the SIE
  waits for the PHY, with no time limit, so a damaged packet would stop every
  transaction (SOFs and polls too) until the FPGA restarts. A transaction
  still running after 2 ms resets the PHY and SIE (16 clocks) and ends as a
  timeout; register 0x00E counts these and the MCU logs each one. Tested in
  sim by cutting a device's report off before its end of packet.
- **MCU, once per second:** a slot with poll errors on half its polls a
  second (at most 20 needed, at least 1: an endpoint polled every 100 ms
  needs 5) for 3 s in a row is set up again (behind the hub: that port is reset and
  enumerated; the root device: everything starts over). A quiet pad only
  NAKs, which never counts, so having no reports never triggers it.
- **Hub ports:** a connected device whose port the hub disabled is forgotten
  and set up again. A connection change (even one already plugged in again
  by the next scan) clears the port's unsupported mark and retry history.
  Set-up failures are retried while the device stays
  connected, after 0.25, 2, 4, 8, 16, 32, then every 60 s (never given up
  on). The quick first retry is for the GET_DESCRIPTOR timeouts some
  devices give just after their port reset, which every core switch does;
  with a 2 s first retry they held a pad back for several seconds on the
  way back to the menu (2026-12-01);
  low-speed devices behind the hub are marked unsupported until unplugged.
  Failed enumeration and unsupported low-speed devices now have their port
  disabled before another child is reset. Otherwise a failed device can stay
  at address zero and collide with the next device. Cleanup explicitly targets
  the hub and verifies PORT_ENABLE cleared; if it cannot confirm isolation,
  enumeration stops and the existing root-restart path runs. Reset command,
  status-read failures and a stuck reset cannot use stale status as success.
  Host regression: `python3 tools/usb_hub_test.py` (ASan/UBSan; original code
  fails the simulated address-zero collision case). Jay confirmed repeated
  DOSPGA exits keep input working after installation (2026-12-07); broader
  intermittent-USB acceptance remains open.
  The hub's status reads failing for 2 s starts everything over.
- **Root device:** set-up failures are retried after 1, 2, 4 ... 30 s.
- **Error log:** each second a slot had poll errors is logged with the time,
  the slot and device, the count and the last error's type; watchdog resets
  too. The last 32 entries, kept across core loads: console `usb errors`,
  `/api/usb` "errlog". A slot's error count is cleared when it is set up, so
  counts from before (another device, an S3 restart) are not imported.

## Hubs

One full-speed hub on the root port (05E3:0610 on the rig). The MCU powers its
ports, checks port status every 0.5 s, resets and enumerates full-speed
devices, and forgets removed ones. Not yet: low-speed devices behind the hub
(need PRE packets), hubs behind the hub.

Each device: every HID interface is judged on its own. Boot keyboards and HID
gamepads (buttons or a hat in the report descriptor) and XInput pads get a
poll slot; boot mice and other interfaces are skipped. Keyboards and the first
pad go to player 1, the second pad to player 2.

## Controllers screen (main/pads.c)

In the main menu (Settings > Controllers on the home screen) and in the in-game menu.

- One line per device (product string, else VID:PID) with its player. Left,
  Right or A switch it; the choice is saved per model in NVS (`pVVVVPPPP`) and
  used whenever that model is plugged in. A second identical pad takes the
  other player (plug order). Without a saved choice: keyboards player 1, pads
  the player with fewer pads (first pad 1, second pad 2).
- Swap players: every device switches.
- Set up a pad: press any button on the pad, then a table for that pad: one
  row per function (Up Down Left Right A B X Y Select Start, L/R shoulder,
  L/R trigger, Home) with what it is now ("button 3", "D-pad up", "L stick
  left", ...; the main menu also shows what the NES does with it). Moving and
  choosing use the pad's current layout (or keyboard, web, S1/S2). A on a row:
  press the new control (hold any 2 s: nothing). "Learn all, one by one":
  every row in turn, hold any 2 s to skip, no time limit, saved at the end.
  Editing a single row exchanges two occupied assignments in one save.
  An empty row can take a button from a non-navigation action. The old
  row becomes blank. To free a direction, A or B, reassign it first.
  Learn all asks again on duplicates.
- Recovery without A or Start — press Right to open Controllers from
  Settings. Highlight **Reset P1** (or the desired player) and hold
  Right for three seconds. Releasing early cancels the countdown.
  This saves the device's original directions, A and B only. Other
  actions, including Start and Select, are free to assign. The loader's
  **Set up a pad** table also offers **Reset to basics**. In-game
  **Automatic layout** continues to restore only the selected alternate.
  An inherited layout stays protected.
- Web recovery — return to the loader and close Controllers. Under
  **Board > Controllers**, confirm **Reset to basics**. This applies
  the same six controls to the primary map for this model and interface,
  preserving player assignments and alternate layouts. Reports are a wrapping
  counter across USB inputs. A steady count alone cannot tell whether
  a pad is idle or disconnected from its receiver.
- B on another device
  cancels a press. While learning, the pad's map is empty (it drives
  nothing). Saved per model and interface in NVS (`mVVVVPPPPI`) as the slot
  map, used instead of the descriptor's map. `*` after a name = set up.
- Turbo X/Y (in game, cores with register 0xB01).
- Per-core layouts (2026-12-01; design review). A pad can have its
  own layout for one core, kept beside the default as `mVVVVPPPPICC` (CC
  the shell core id: 0x02 NES, 0x03 Atari, 0x04 CoCo 2...), so it follows
  that core across updates and slot moves (main/padlayout.c).
  - At set-up (every core change) a pad gets the running core's own layout
    if it has one, else the default (`mVVVVPPPPI`, as before), else the
    automatic one. The menu core always uses the default.
  - The main menu's Controllers edits the default, as before.
  - In a game the set-up table says whose layout it is ("Set up: NVIDIA
    Controller (CoCo 2)" or "(default layout)") and has one more row: "Use
    a layout for CoCo 2 only" (a copy of the layout in use becomes the
    core's own) or "Back to the default layout" (the core's own is deleted;
    the default, or without one the automatic layout, applies at once).
  - A game never edits the default: while its core inherits it, Learn,
    the rows and Automatic layout say to choose a layout for this core
    first. With its own, they edit that; Automatic layout makes the core's
    own the descriptor's map (it stays the core's own).
  - Each change has three outcomes (usb_save_t): nothing stored, stored
    and on every pad of the model, or stored but a pad's map not written.
    The live mapping changes only after a successful store. Learning
    blanks the pad while it runs, so a failed save puts the map from
    before learning back on the pad and in the table ("Could not save: no
    change"). Stored but not written says "Stored; the pad gets it at the
    next launch" and keeps the stored layout in the table (Codex review).
    tools/pads_test.c drives the screen on a simulated pad through
    single-row learning and Learn all with all three outcomes, in the main
    menu and in a game, and the layout row's three outcomes both ways.
  - tools/padlayout_test.c: the keys, which layout applies per core, the
    menu core, deleting (inheritance at once), switching cores, failures.
  - Board (2026-12-01): a CoCo 2 layout made from the in-game menu,
    the other cores keeping the default, and Back to the default layout,
    with the NVIDIA Shield controller.

Learning (usb_learn): the S3 keeps every input field of the slot's report
(from the HID report descriptor; XInput: fixed layout) and compares the slot's
last report (+0x80) with the one at rest. A 1-bit field that went on is a
button (mode 0). A hat that left its null value is a hat entry (mode 3, with
the neighbouring diagonals). Another field moved 40% of its range is an axis:
the byte with its top bits, threshold half-way (modes 1/2, or 4/5 when signed).
Keyboards keep their fixed keys.

## Not in use (2026-12-08)

Four poll slots. A new interface gets a free one; when none is free, a
gamepad (HID or XInput) or keyboard takes the last mouse's slot. The loader
is driven by pads and keyboards, never by a mouse, so a mouse gives way and
never takes a slot (usbclass.c `usb_slot_pick`, tools/usbclass_test.c).
Found in the fresh-install rehearsal: two keyboard+mouse receivers filled all
four slots and the gamepad got none.

Inputs left out are recorded with a reason (`usb_issues`): slots full, gave
way (a mouse), set-up failing, low-speed behind the hub, a nested hub, or
nothing usable on the device. Interfaces the user's receiver roles turn off
are not listed. The Controllers screen shows them under the devices with
"Some USB devices are not in use: details on the web page"; GET /api/usb has
`issues`, `devices` (advertised/active/stored roles) and `control`.

When a device is unplugged and a slot comes free, a device behind the hub
that is waiting for one is set up again (`reseat`): it is only marked, keeps
its address (new_addr) and is forgotten right before its own port reset, so
no other port can be given that address in between. The poll-error re-setup
uses the same path. tools/usb_hub_test.py runs the production code with a
device attaching on another port between the scans.

Menu banner: no gamepad or keyboard poll slot for 8 s (after USB set-up
starts again on a core change) shows a highlighted banner over the bottom
three rows with the web address and IP; the menu stays visible and usable
(S1/S2, web). The home screen's message/hint/details regions are off while
it shows. "Set up" means a poll slot, not measured input.

## Status (2026-11-24)

NVIDIA SHIELD controller (0955:7214, "NVIDIA Controller v01.04"): one HID
interface, report ID 1: 8-bit hat (byte 2, 0-7, null 0x80: mode 3 reads only a
nibble and would see Up, so the automatic map uses the left stick; pad set-up
maps each direction by exact value, mode 6 / mode 1 "< 1", no diagonals), buttons
with usages 1 2 4 5 7 8 14 15 12 30 29 28, Home/Back/Search as consumer-page
bits, 16-bit sticks and triggers. It timed out on requests right after
SET_CONFIGURATION: the S3 now waits 50 ms there, and a failed report
descriptor read fails the set-up (retried) instead of leaving the pad unused.
Later: a whole-byte hat mode in the fabric (diagonals for such pads).
Its descriptor layout puts X/Y/Start/Back elsewhere than the default order:
pad set-up is the fix.

## Status (2026-11-23)

Board, rig hub with a Microsoft receiver (045E:0745), a Logitech receiver
(046D:C534) and a SanDisk drive (0781:5597): hub at address 1, both receivers'
keyboard interfaces on slots 0/1, the mouse interface and the drive skipped.
About 1 in 120 transactions is retried (USB three strikes). A core reload
through the API used to leave the MCU thinking the old set-up was live; the
ops generation counter and an SOF check now restart USB after any reload.
