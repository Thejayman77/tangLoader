# Display-mode findings, 2026-12-07

Panel: UCTRONICS 7" U6104 (UC-595), native 1024x600 glass behind a Realtek
RTD2660H scaler board. Evidence only, unless marked as interpretation.

## EDID (read through the Nano's DDC pins 52/53, edid_read.v)
- Archived [256-byte EDID](u6104-edid.hex). Both 128-byte blocks checksum to zero. The CTA extension includes HDMI vendor block `65 03 0C 00 10 00` and audio descriptor `09 07 07` (two-channel LPCM). The panel advertises HDMI.
- Established: 640x480@60/75, 720x400@70, 800x600@60/75, 1024x768@60/75, 1280x1024@75.
- Standard: 1280x1024@60, 1600x1200@60, 1920x1200@60, 1152x864@75.
- Preferred: 1920x1080@60. CEA VICs include 720p60 (4) and 720p50 (19).
- Range: 56-76 Hz, 30-81 kHz, 170 MHz. No 1024x600 mode is listed.

## What locked (DVI unless noted)
| Slot | Mode | Clock | Result |
|---|---|---|---|
| 11 | 1024x600 CVT-like (1312x624) | 48.6 MHz | black |
| 12 | 1024x600 panel-typical (1344x635) | 51.3 MHz | black |
| 16, 17 | 1024x600, Pi `hdmi_cvt 1024 600 60 6` line rate, vsync 7 | 48.6 / 49.37 MHz | black |
| 15 | 1024x768 VESA DMT | 64.8 MHz | picture |
| 18 | 1024x768, 806 lines, 48.32 kHz | 57.6 MHz | picture |
| 19 | 720p, hdl-util encoder, HDMI signaling | 74.25 MHz | picture |
| 20 | 720p, hdl-util encoder, DVI | 74.25 MHz | picture |
| DOSPGA | 640x480 | 25.2 MHz | picture |

## Why the platform's own 720p path was black (isolated)
Controlled comparison; each row changes one thing from the row it cites.
- 14: original failing build (gw_dvi_tx, vsync on whole lines 725-729): black (reproduced).
- 21: 14 rebuilt from current source: black.
- 22: 21 with vsync aligned to the hsync leading edge, still starting in line 725: black.
- 24: 21 with constraints at the real 371.25 MHz serial clock: black.
- 25: 21 with the TMDS clock lane driven by the pixel clock: black.
- 26 (V3): working 720p build, encoder replaced by gw_dvi_tx, sync placed as hdl-util does: picture.
- 27 (V4): 26 with only the vsync placement changed to lines 725-729: black.

Cause: vertical sync placement. Working placement (hdl-util, CEA-861 line
counting from the hsync leading edge): vsync starts at the hsync leading edge
in line 724 and ends at the hsync leading edge in line 729, counting lines
from the first active line. The platform generators start vsync at the
beginning of line 725, one line late by that count. gw_dvi_tx (encoder and
serializer) is not at fault: it works at 720p when given the CEA placement.
Fix for 720p modes: place vsync per CEA as above. Verified only on this panel.

## Measurement pattern (slot 23, 720p, hdl-util DVI)
Observed (photo): left red, top blue and bottom yellow edge bars visible; the
right green bar not apparent; white/magenta/cyan inset frames at 16/32/64 px
visible on all four sides. The dark surround is inactive glass, not
scaler-added margin.
Simulation (Verilator, hdl-util DVI path): the pattern's picture was not
registered one clock as the encoder expects, so the transmitted line is
shifted one pixel: column 0 lost, green sent at 1275-1278, column 1279 black.
The green bar is in the signal. Unresolved: why it is not seen, and how many
columns the panel drops at the right.
Unresolved: geometry. If 1280x720 fills the 1024x600 area with square panel
pixels, the picture is 4.17% taller than true; the photo cannot settle this.
No panel-specific compensation goes into defaults.

## Corrected sync on our own generator (VS_CEA), 2026-12-07
| Slot | Timing | Clock | Result |
|---|---|---|---|
| 28 | 720p 1650x750 (standard) | 74.25 MHz | picture (fix verified on paneltest_top + gw_dvi_tx) |
| 29 | 720p 1652x750 | 74.25 MHz | black |
| 30 | 720p 1650x751 | 74.25 MHz | picture (59.920 Hz) |
| 31 | 1024x768 1193x806 | 57.6 MHz | picture (59.902 Hz) |
| 32 | 1024x768 1194x805 | 57.6 MHz | picture (59.927 Hz) |
| 33 | 1024x600 1536x625 (the menu's timing) | 57.6 MHz | black |
| 34 | 1024x600 1323x624, vsync 7 (Pi CVT line rate) | 49.37 MHz | black |
| 35 | 1024x600 1344x635 (fp 160/12, sync 20/3, H- V-) | 51.3 MHz | picture |

Slot 12 had slot 35's timing with the old vsync placement and was black, so
the late vsync also blocked native 1024x600 on this panel. Frame totals
matter as well (33, 34 black with the corrected sync).

Edge measurement, slot 36 (slot 35's timing, lines at 0/2/4/8/16/32 px from
each edge): left and bottom show every line; top shows red (2) but not white
(0); right shows green (8) but not yellow (4), red or white. So 1-2 rows are
not visible at the top and 5-8 columns at the right; the rest is 1:1 on the
glass. Cause not established (capture offset in the scaler is a hypothesis).

Rates against a CoCo frame (59.922751 Hz): 1650x751 -45 ppm, 1194x805 +72 ppm,
1193x806 -345 ppm, 1344x635 at 51.3 MHz +3.1 per mille (a nudged total is untested).

## 1024x600 at the existing 57.6 MHz clock (corrected sync), 2026-12-07
| Slot | Timing | Result |
|---|---|---|
| 33 | 1536x625 (fp 160, sync 136; V fp 3, sync 6), 60.0 Hz | black |
| 37 | 1344x714 (fp 160, sync 20; V fp 12, sync 3), 60.02 Hz | picture |
| 38 | 1344x635 (same blanking widths), 67.49 Hz | picture |
A separate video clock is not needed for 1024x600 on this panel: the 57.6 MHz
clock works with a 1344-clock line and the corrected vsync. What in 1536x625
makes it fail (line rate, hsync width or blanking) is not isolated.

## What this panel needs at 1024x600 (isolated), 2026-12-07
| Slot | Change from slot 33 (1536x625, hsync 136, corrected vsync) | Result |
|---|---|---|
| 39 (T1) | hsync 136 -> 20 only | black |
| 41 (T3) | 625 -> 640 lines only | picture |
| 40 (T2) | arcade 1485x640, hsync 20 | picture |
With 37/38 (1344 wide, 714/635 lines): line width and hsync width do not
matter here; a 625-line frame (25 blank lines) is rejected and 635-714 lines
are accepted. Two requirements, each shown by a single-change pair:
1. vsync placed per CEA (slots 12 vs 35; 720p V3 vs V4),
2. more vertical blanking than 25 lines (slot 33 vs 41).
Where the blanking limit lies between 25 and 35 lines is not measured.
