/* Host test of main/padaxis.c: which report fields become analog stick
 * entries (docs/USB.md, "Analog sticks").
 *   cc -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -I main tools/padaxis_test.c main/padaxis.c \
 *      -o /tmp/padaxis_test && /tmp/padaxis_test
 * Cases: a Shield-like layout (report ID 1, 16-bit sticks), XInput (Y up:
 * inverted), 8-bit unsigned and signed, a 10-bit axis in 16 bits, a
 * partial range, not byte-aligned, a field past byte 63, a missing right
 * stick, a missing Y, an axis listed twice (the last counts), and other
 * fields (triggers, buttons) ignored. */
#include <stdio.h>
#include <string.h>

#include "padaxis.h"

static int fails;
#define CHECK(c, what)                                  \
    do {                                                \
        if (!(c)) {                                     \
            printf("FAIL: %s\n", what);                 \
            fails++;                                    \
        }                                               \
    } while (0)

static int run(const char *name, const padaxis_field_t *f, int nf, int yup, int want_ok, const uint8_t want[8], const char *want_log)
{
    uint8_t out[8];
    char log[160];
    int ok = padaxis_entries(f, nf, yup, out, log, sizeof log);
    char m[200];
    snprintf(m, sizeof m, "%s: sticks %d, want %d", name, ok, want_ok);
    CHECK(ok == want_ok, m);
    snprintf(m, sizeof m, "%s: entries %02X %02X %02X %02X %02X %02X %02X %02X", name, out[0], out[1], out[2], out[3], out[4], out[5],
             out[6], out[7]);
    CHECK(!memcmp(out, want, 8), m);
    snprintf(m, sizeof m, "%s: log '%s', want '%s'", name, log, want_log);
    CHECK(!want_log || !strcmp(log, want_log), m);
    printf("  %-28s %s\n", name, log);
    return ok;
}

int main(void)
{
    /* Shield-like: report ID byte, buttons, hat at byte 3, sticks 16-bit signed at bytes 4.. (offsets incl. the ID) */
    padaxis_field_t shield[] = {
        {8, 1, 0, 0, 1}, {24, 8, 0, 0, 7},
        {32, 16, PADAX_LX, -32768, 32767}, {48, 16, PADAX_LY, -32768, 32767},
        {64, 16, PADAX_RX, -32768, 32767}, {80, 16, PADAX_RY, -32768, 32767},
        {96, 8, 7, 0, 255}, /* a trigger */
    };
    run("shield-like", shield, 7, 0, 3, (uint8_t[8]){0x85, 1, 0x87, 1, 0x89, 1, 0x8B, 1}, "left 16-bit signed, right 16-bit signed");
    /* XInput: sticks at bytes 6-13, Y up */
    padaxis_field_t xin[] = {{48, 16, PADAX_LX, -32768, 32767}, {64, 16, PADAX_LY, -32768, 32767},
                             {80, 16, PADAX_RX, -32768, 32767}, {96, 16, PADAX_RY, -32768, 32767}};
    run("xinput", xin, 4, 1, 3, (uint8_t[8]){0x87, 1, 0x89, 3, 0x8B, 1, 0x8D, 3}, "left 16-bit signed, Y up, right 16-bit signed, Y up");
    /* 8-bit unsigned (most cheap pads), and signed */
    padaxis_field_t u8[] = {{8, 8, PADAX_LX, 0, 255}, {16, 8, PADAX_LY, 0, 255}, {24, 8, PADAX_RX, -128, 127}, {32, 8, PADAX_RY, -128, 127}};
    run("8-bit", u8, 4, 0, 3, (uint8_t[8]){0x81, 0, 0x82, 0, 0x83, 1, 0x84, 1}, "left 8-bit unsigned, right 8-bit signed");
    /* a 10-bit axis in 16 bits: the right stick unsupported, the left fine */
    padaxis_field_t ten[] = {{8, 8, PADAX_LX, 0, 255}, {16, 8, PADAX_LY, 0, 255}, {24, 10, PADAX_RX, 0, 1023}, {40, 16, PADAX_RY, 0, 65535}};
    run("10 bits", ten, 4, 0, 1, (uint8_t[8]){0x81, 0, 0x82, 0, 0, 0, 0, 0}, "left 8-bit unsigned, right unsupported: Z is 10 bits");
    /* a partial range in 16 bits */
    padaxis_field_t part[] = {{8, 16, PADAX_LX, 0, 1023}, {24, 16, PADAX_LY, 0, 1023}};
    run("partial range", part, 2, 0, 0, (uint8_t[8]){0}, "left unsupported: X range 0..1023 in 16 bits, right none");
    /* not byte-aligned */
    padaxis_field_t odd[] = {{12, 8, PADAX_LX, 0, 255}, {20, 8, PADAX_LY, 0, 255}};
    run("not aligned", odd, 2, 0, 0, (uint8_t[8]){0}, "left unsupported: X not byte-aligned, right none");
    /* past byte 63 */
    padaxis_field_t far[] = {{8, 8, PADAX_LX, 0, 255}, {504, 16, PADAX_LY, 0, 65535}};
    run("past 63", far, 2, 0, 0, (uint8_t[8]){0}, "left unsupported: Y past byte 63, right none");
    /* missing Y: the left stick isn't valid; missing right stick: none */
    padaxis_field_t noy[] = {{8, 8, PADAX_LX, 0, 255}, {16, 8, PADAX_RX, 0, 255}, {24, 8, PADAX_RY, 0, 255}};
    run("missing Y", noy, 3, 0, 2, (uint8_t[8]){0, 0, 0, 0, 0x82, 0, 0x83, 0}, "left unsupported: Y missing, right 8-bit unsigned");
    /* X listed twice (DragonRise): the last counts */
    padaxis_field_t twice[] = {{8, 8, PADAX_LX, 0, 255}, {16, 8, PADAX_LX, 0, 255}, {24, 8, PADAX_LY, 0, 255}};
    run("X twice", twice, 3, 0, 1, (uint8_t[8]){0x82, 0, 0x83, 0, 0, 0, 0, 0}, "left 8-bit unsigned, right none");
    /* buttons and triggers only */
    padaxis_field_t none[] = {{8, 1, 0, 0, 1}, {16, 8, 7, 0, 255}};
    run("no sticks", none, 2, 0, 0, (uint8_t[8]){0}, "left none, right none");
    printf(fails ? "FAILED: %d\n" : "PASS\n", fails);
    return fails != 0;
}
