/* Analog stick entries from a pad's report fields: see padaxis.h. */
#include "padaxis.h"

#include <stdio.h>
#include <string.h>

static const char *ax_name[5] = {"", "X", "Y", "Z", "Rz"};

/* 1 and the entry, or 0 and why not */
static int one(const padaxis_field_t *f, int which, bool invert, uint8_t e[2], char *why, size_t n)
{
    const char *a = ax_name[which];
    if (!f) {
        snprintf(why, n, "%s missing", a);
        return 0;
    }
    if (f->off % 8) {
        snprintf(why, n, "%s not byte-aligned", a);
        return 0;
    }
    if (f->size != 8 && f->size != 16) {
        snprintf(why, n, "%s is %d bits", a, f->size);
        return 0;
    }
    bool sgn;
    if (f->size == 8 && f->lmin == 0 && f->lmax == 255) sgn = false;
    else if (f->size == 8 && f->lmin == -128 && f->lmax == 127) sgn = true;
    else if (f->size == 16 && f->lmin == 0 && f->lmax == 65535) sgn = false;
    else if (f->size == 16 && f->lmin == -32768 && f->lmax == 32767) sgn = true;
    else {
        snprintf(why, n, "%s range %ld..%ld in %d bits", a, (long)f->lmin, (long)f->lmax, f->size);
        return 0;
    }
    int top = (f->off + f->size - 1) / 8;
    if (top > 63) {
        snprintf(why, n, "%s past byte 63", a);
        return 0;
    }
    e[0] = (uint8_t)(0x80 | top);
    e[1] = (uint8_t)((invert ? 2 : 0) | (sgn ? 1 : 0));
    snprintf(why, n, "%d-bit %s", f->size, sgn ? "signed" : "unsigned");
    return 1;
}

int padaxis_entries(const padaxis_field_t *f, int nf, bool y_up, uint8_t out[8], char *log, size_t n)
{
    const padaxis_field_t *ax[5] = {0};
    for (int i = 0; i < nf; i++)
        if (f[i].ax >= PADAX_LX && f[i].ax <= PADAX_RY) ax[f[i].ax] = &f[i]; /* the last one counts */
    memset(out, 0, 8);
    int ok = 0;
    size_t L = 0;
    if (n) log[0] = 0;
    for (int s = 0; s < 2; s++) {
        uint8_t ex[2], ey[2];
        char wx[48], wy[48];
        int gx = one(ax[1 + 2 * s], 1 + 2 * s, false, ex, wx, sizeof wx);
        int gy = one(ax[2 + 2 * s], 2 + 2 * s, y_up, ey, wy, sizeof wy);
        const char *side = s ? "right" : "left";
        if (gx && gy) {
            memcpy(out + 4 * s, ex, 2);
            memcpy(out + 4 * s + 2, ey, 2);
            ok |= 1 << s;
            if (!strcmp(wx, wy)) L += snprintf(log + L, L < n ? n - L : 0, "%s%s %s%s", s ? ", " : "", side, wx, y_up ? ", Y up" : "");
            else L += snprintf(log + L, L < n ? n - L : 0, "%s%s X %s, Y %s%s", s ? ", " : "", side, wx, wy, y_up ? " (up)" : "");
        } else if (!ax[1 + 2 * s] && !ax[2 + 2 * s])
            L += snprintf(log + L, L < n ? n - L : 0, "%s%s none", s ? ", " : "", side);
        else
            L += snprintf(log + L, L < n ? n - L : 0, "%s%s unsupported: %s", s ? ", " : "", side, gx ? wy : wx);
    }
    return ok;
}
