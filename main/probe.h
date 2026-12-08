#pragma once
#include <stdbool.h>

/* Passive check of the four JTAG lines: never drives them. For each pin it
 * measures the voltage with the C3's internal pull-up and then pull-down
 * (~45K). A push-pull driver (e.g. the BL616 holding a line) barely moves;
 * a floating line swings rail to rail; a resistor-pulled line moves part way.
 * Returns true when TCK/TMS/TDI are safe to drive. TDO is input-only on
 * the S3: its measurement is diagnostic and cannot veto attachment. */
bool probe_lines(bool verbose);
