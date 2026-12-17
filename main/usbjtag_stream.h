/* Protocol 8 SRAM stream. Tokens 0..127 precede 1..128 literal bytes.
 * Tokens 128..191 and 192..255 mean 3..66 bytes of 00 and FF respectively. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define USBJTAG_PACKED_OP 0x15
#define USBJTAG_STREAM_LIMIT 4096u

static inline bool usbjtag_run_start(const uint8_t *p, size_t left)
{
    return left >= 3 && (p[0] == 0 || p[0] == 255) && p[0] == p[1] && p[0] == p[2];
}

/* Zero means use the ordinary stream op. Writes at most capacity bytes. */
static inline size_t usbjtag_pack(const uint8_t *p, size_t left, uint8_t *out, size_t capacity)
{
    size_t used = 0;
    while (left) {
        size_t n = 1;
        if (used == capacity) return 0;
        if (usbjtag_run_start(p, left)) {
            n = 3;
            while (n < left && n < 66 && p[n] == p[0]) n++;
            out[used++] = (p[0] ? 192 : 128) + n - 3;
        } else {
            while (n < left && n < 128 && !usbjtag_run_start(p + n, left - n)) n++;
            if (capacity - used - 1 < n) return 0;
            out[used++] = n - 1;
            memcpy(out + used, p, n);
            used += n;
        }
        p += n;
        left -= n;
    }
    return used;
}

static inline unsigned usbjtag_span(uint8_t token)
{
    return token < 128 ? token + 1u : (token & 63u) + 3u;
}

/* Check the whole operation before driving any edges. */
static inline bool usbjtag_packed_valid(const uint8_t *p, size_t size, size_t expanded)
{
    if (!expanded || expanded > USBJTAG_STREAM_LIMIT) return false;
    while (size) {
        uint8_t token = *p++;
        size--;
        unsigned n = usbjtag_span(token);
        if (n > expanded) return false;
        expanded -= n;
        if (token < 128) {
            if (n > size) return false;
            size -= n;
            p += n;
        }
    }
    return expanded == 0;
}
