#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Analog sticks (docs/USB.md, "Analog sticks"): which of a pad's report
 * fields become the fabric's axis entries (slot +0x10-0x17: LX LY RX RY, two
 * bytes each: byte 0 bit 7 valid, bits 5-0 the top byte's index; byte 1
 * bit 0 signed, bit 1 invert). */

enum { PADAX_NONE, PADAX_LX, PADAX_LY, PADAX_RX, PADAX_RY }; /* = main/usb.c's AX_LX..AX_RY */

typedef struct {
    uint16_t off;   /* bits from the report start, the report ID byte included */
    uint8_t size;   /* bits */
    uint8_t ax;     /* PADAX_* (other values: not a stick axis) */
    int32_t lmin, lmax;
} padaxis_field_t;

/* The entries for one slot's fields (all from the slot's report ID). An
 * axis is supported only when byte-aligned, 8 or 16 bits, with the field's
 * full logical range (0..255, -128..127, 0..65535, -32768..32767) and its
 * top byte within the 64-byte report; a stick only when both its axes are.
 * y_up: the layout's Y grows upward (XInput), so Y is inverted. When a
 * stick's axis is listed more than once, the last one counts (as the
 * parser's X). Returns bit 0 left stick, bit 1 right; out gets 8 bytes
 * (zero for a stick that isn't supported); log gets one line ("left 16-bit
 * signed, right unsupported: Z is 10 bits in 16"). */
int padaxis_entries(const padaxis_field_t *f, int nf, bool y_up, uint8_t out[8], char *log, size_t n);
