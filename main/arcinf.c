#include "scratch.h"
/* arc_inflate (arcade.h) with the ROM's tinfl, as storage.c uses it. The
 * whole output buffer is there at once (non-wrapping), so a stream that
 * would write past size stops with "more output". */
#include <string.h>

#include "arcade.h"
#include "miniz.h"

#define IN_CHUNK 4096

int arc_inflate(const arc_src_t *s, uint32_t off, uint32_t csize, uint8_t *out, uint32_t size)
{
    static TL_SCRATCH tinfl_decompressor inf; /* about 11 KB: one inflate at a time (the launch) */
    static TL_SCRATCH uint8_t in[IN_CHUNK];
    tinfl_init(&inf);
    uint32_t left = csize, done = 0;
    size_t in_pos = 0, in_len = 0;
    for (;;) {
        if (in_pos == in_len && left) {
            uint32_t k = left < IN_CHUNK ? left : IN_CHUNK;
            if (!s->read(s->ctx, off, in, k)) return ARC_INF_READ;
            off += k, left -= k;
            in_pos = 0, in_len = k;
        }
        size_t in_n = in_len - in_pos, out_n = size - done;
        mz_uint32 flags = TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF | (left ? TINFL_FLAG_HAS_MORE_INPUT : 0);
        tinfl_status st = tinfl_decompress(&inf, in + in_pos, &in_n, out, out + done, &out_n, flags);
        in_pos += in_n, done += out_n;
        if (st == TINFL_STATUS_DONE) return done == size ? ARC_INF_OK : ARC_INF_SHORT;
        if (st == TINFL_STATUS_HAS_MORE_OUTPUT) return ARC_INF_LONG;
        if (st < TINFL_STATUS_DONE) return ARC_INF_DAMAGED;
        if (st == TINFL_STATUS_NEEDS_MORE_INPUT && !left && in_pos == in_len) return ARC_INF_DAMAGED; /* cut off */
    }
}
