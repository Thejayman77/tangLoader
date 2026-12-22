# HDMI display compatibility and the corrected timing

The reference display is the UCTRONICS U6104 (UC-595, RTD2660H controller) panel used in
the enclosure. Other displays can be tested and reported by contributors;
a broad display test matrix is not a release requirement.

## The black-screen issue we found

An external monitor displayed earlier builds while the enclosure panel
showed a black screen. That initially made 1024×600 support look like the
problem. Controlled test builds instead identified two timing issues:

- **Vertical sync placement:** the old timing generators placed the pulse
  one line late relative to the horizontal-sync-based line count used by
  the working reference. The correction changes both the line placement
  and the horizontal position of the vertical-sync transitions. Merely
  aligning the transitions to horizontal sync while retaining the late
  line did not fix the 720p test.
- **Vertical blanking:** with corrected sync, the panel still rejected the
  menu's 1536×625 total frame. Changing only the vertical total to 640
  produced a picture. With 600 active lines, that changes blanking from
  25 to 40 lines. The exact minimum accepted blanking was not established.

The same platform TMDS encoder (`gw_dvi_tx`) produced a working 720p test
when supplied corrected timing. Replacing the encoder or abandoning the
panel was not necessary. Both HDMI and plain-DVI test variants displayed
successfully on this panel. These were diagnostic builds; selectable 720p
output is not available in V2.

The production native-output paths now use corrected sync placement and
640 total lines at a 57.6 MHz pixel clock. Horizontal totals and refresh
rates vary by core to accommodate machine timing. DOSPGA retains its
separate 640×480 output. These remain custom 1024×600 timings, not a claim
that 1024×600 is a standard CEA mode or that every display accepts them.

Thus the sync is more accurate than before, and the frame blanking has
been adjusted to a configuration that works on the reference panel. A
previously tolerant monitor was not evidence that the old signal was
correct. Conversely, one black screen was not evidence that the panel
could never display the requested resolution.

## If another display shows a similar black screen

1. Record the exact core/build, display/controller model, connection path,
   and whether the display reports no signal or displays a lit black image.
   Include EDID or the reported input mode when available.
2. Check the actual generated timing: pixel clock, active dimensions,
   horizontal/vertical totals, porch lengths, sync widths and polarities,
   and the positions of vertical-sync transitions within a horizontal line.
   A matching resolution label alone does not describe the entire signal.
3. Compare controlled test patterns, changing one timing property at a
   time. Verify the signal generator before blaming the display or encoder.
   Use a border/grid pattern to distinguish successful lock from cropping
   or scaling after lock.
4. Report the working and failing combinations. Keep display-specific
   adjustments separate from defaults unless evidence supports a general
   correction. Do not copy diagnostic timing changes into a game core
   without checking its game clocks, buffering and synchronization.

The original controlled comparisons and their limits are recorded in
[panel-test findings](../experiments/paneltest/FINDINGS.md), particularly
“Why the platform's own 720p path was black” and “What this panel needs at
1024x600.” The exported findings are evidence; the diagnostic binaries are
not part of the release pack.
