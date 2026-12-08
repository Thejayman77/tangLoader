#include "gfx.h"

#include "shell.h"

#define SLOT_REGS 0x200200u /* + 16k: tl_gfx.v */
#define WIN_REGS 0x200300u

bool gfx_window(int row, int stride)
{
    uint8_t r[4] = {row & 0xFF, (row >> 8) & 0x1F, stride & 0xFF, (stride >> 8) & 0x7};
    return shell_stream_to_core(WIN_REGS, r, sizeof r);
}

bool gfx_slot(int k, int row, int x, int y, int src_w, int dw, int h, bool key0)
{
    if (k < 0 || k >= GFX_SLOTS || src_w < 1 || src_w > 1024 || dw < 1 || h < 1) return false;
    x &= ~3;
    int words = (src_w + 3) / 4, step = src_w * 256 / dw;
    if (x / 4 + words > 256) words = 256 - x / 4; /* the line buffer's end */
    uint8_t r[14] = {row & 0xFF, (row >> 8) & 0x1F, x & 0xFF, (x >> 8) & 0x7, y & 0xFF, (y >> 8) & 0x3,
                     (uint8_t)(words - 1), dw & 0xFF, (dw >> 8) & 0x7, h & 0xFF, (h >> 8) & 0x3,
                     step & 0xFF, (step >> 8) & 0x3, (uint8_t)((key0 ? 2 : 0) | 1)};
    return shell_stream_to_core(SLOT_REGS + 16u * k, r, sizeof r);
}

bool gfx_slot_off(int k)
{
    static const uint8_t off = 0;
    return k >= 0 && k < GFX_SLOTS && shell_stream_to_core(SLOT_REGS + 16u * k + 13, &off, 1);
}

bool gfx_slots_off(void)
{
    bool ok = true;
    for (int k = 0; k < GFX_SLOTS; k++) ok = gfx_slot_off(k) && ok;
    return ok;
}
