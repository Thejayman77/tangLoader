/* Host test of main/pads.c (the Controllers screen) on a simulated pad: when
 * saving a learned layout fails, the map from before learning goes back on
 * the pad (learning blanks it) and in the table; when it succeeds, the new
 * one is on the pad; when it is stored but the pad's map can't be written,
 * the screen says so (not "no change") and keeps the stored layout in the
 * table. Single-row learning and Learn all, from the main menu (the default)
 * and in a game with the core's own layout; the layout row's three outcomes.
 *   cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined -I tools/stubs -I main \
 *      tools/pads_test.c main/pads.c -o /tmp/pads_test && /tmp/pads_test */
#include <stdio.h>
#include <string.h>

#include "padlayout.h"
#include "pads.h"
#include "usb.h"

static int fails;
#define CHECK(c, what)                    \
    do {                                  \
        if (!(c)) {                       \
            printf("FAIL: %s\n", what);   \
            fails++;                      \
        }                                 \
    } while (0)

/* ---- the simulated pad (slot 0) and its fabric map */
static uint8_t fabric[64], orig[64];
static usb_save_t save_r = USB_SAVE_OK, lay_r = USB_SAVE_OK;
static int64_t now;
static int resets;
static int ctl = 0, n_learned = 0, layout = PADLAYOUT_DEFAULT;
bool usb_slot_get(int slot, usb_slot_t *o)
{
    memset(o, 0, sizeof *o);
    if (slot != 0) return false;
    o->used = o->can_setup = true;
    o->custom = layout != PADLAYOUT_AUTO;
    o->kind = 1, o->dev = 1, o->layout = (uint8_t)layout, o->core = 0x04;
    snprintf(o->name, sizeof o->name, "Pad");
    return true;
}
bool usb_set_player(int slot, int player) { return true; }
bool usb_slot_map_write(int slot, const uint8_t *map64) { memcpy(fabric, map64, 64); return true; }
/* as usb.c: FAILED stores nothing and leaves the live map; NOT_LIVE stored it
 * but the map write failed */
usb_save_t usb_setup_save(int slot, const uint8_t *map64)
{
    if (save_r == USB_SAVE_OK) memcpy(fabric, map64, 64);
    return save_r;
}
usb_save_t usb_setup_basics(int slot) {
    resets++;
    uint8_t basic[64] = {0};
    memcpy(basic, orig, 24);
    return usb_setup_save(slot, basic);
}
usb_save_t usb_setup_forget(int slot) {
    resets++;
    if (save_r == USB_SAVE_OK) memcpy(fabric, orig, 64);
    return save_r;
}
usb_save_t usb_core_layout_new(int slot)
{
    if (lay_r != USB_SAVE_FAILED) layout = PADLAYOUT_CORE;
    return lay_r;
}
usb_save_t usb_core_layout_drop(int slot)
{
    if (lay_r != USB_SAVE_FAILED) layout = PADLAYOUT_DEFAULT;
    return lay_r;
}
bool usb_read_report(int slot, uint8_t *buf, int *len) { memset(buf, 0, 64); *len = 8; return true; }
bool usb_read_map(int slot, uint8_t *map64) { memcpy(map64, fabric, 64); return true; }
/* a control is "pressed" while ctl: each learned one is button n (mode 0, byte 1, bit n) */
int usb_learn(int slot, const uint8_t *base, const uint8_t *cur, bool loose, uint8_t *e)
{
    if (!ctl) return 0;
    if (e) e[0] = 0x81 + n_learned / 8, e[1] = 0, e[2] = (uint8_t)(n_learned++ & 7), e[3] = 0;
    return 1;
}
void usb_describe(int slot, const uint8_t *e, char *out, size_t n)
{
    snprintf(out, n, "%02X%02X%02X%02X", e[0], e[1], e[2], e[3]);
}
/* inputs not in use (usb_issues): none unless a test sets them */
static int n_iss = 0;
int usb_issues(usb_issue_t *out, int max)
{
    int n = n_iss < max ? n_iss : max;
    for (int i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof out[i]);
        out[i].vid = 0x0955, out[i].pid = 0x7214, out[i].kind = 1, out[i].reason = USB_ISS_FULL, out[i].port = 4;
        snprintf(out[i].name, sizeof out[i].name, i ? "" : "NVIDIA Controller");
    }
    return n;
}
bool turbo_present(void) { return false; }
int turbo_get(void) { return 0; }
void turbo_set(int v) {}
const char *turbo_name(int v) { return ""; }
void state_core_name(int core, char *out, size_t n) { snprintf(out, n, "CoCo 2"); }

/* ---- driving the screen */
static void press(uint16_t bit)
{
    pads_service(0, 0, now);
    pads_service(bit, bit, now);
    pads_service(0, 0, now);
}
static void idle(int n)
{
    for (int i = 0; i < n; i++) pads_service(0, 0, now);
}
/* one control: pressed (seen), then let go */
static void control(void)
{
    ctl = 1;
    idle(2);
    ctl = 0;
    idle(2);
}
static char screen[40][128];
static void put(int row, int col, const char *text, int attr, int width)
{
    if (row >= 0 && row < 40) snprintf(screen[row], sizeof screen[row], "%s", text);
}
static bool shows(const char *s)
{
    memset(screen, 0, sizeof screen);
    pads_render(put, 64, 30, 0);
    for (int r = 0; r < 40; r++)
        if (strstr(screen[r], s)) return true;
    return false;
}
#define BIT(b) (1u << (b))
/* main menu (or a game) -> Set up a pad -> this pad -> the table */
static void to_table(bool in_game)
{
    pads_open(in_game);
    idle(1);
    press(BIT(USB_PAD_DOWN));
    press(BIT(USB_PAD_DOWN));            /* the device, Swap players, Set up a pad */
    press(BIT(USB_PAD_A));
    idle(2);                              /* the at-rest report */
    ctl = 1;                              /* a button on the pad picks it */
    idle(1);
    ctl = 0;
    idle(2);
}

static void to_layout_row(void)
{
    press(BIT(USB_PAD_UP));
    press(BIT(USB_PAD_UP));
}

static void run(const char *name, bool in_game, bool all, usb_save_t r)
{
    char m[160];
    for (int i = 0; i < 64; i++) orig[i] = (uint8_t)(0x40 + i);
    memcpy(fabric, orig, 64);
    n_learned = 0, save_r = r;
    to_table(in_game);
    if (!all) press(BIT(USB_PAD_DOWN));  /* the Up row */
    press(BIT(USB_PAD_A));                /* Learn all, or learn Up */
    snprintf(m, sizeof m, "%s: learning blanks the pad", name);
    CHECK(fabric[0] == 0 && fabric[63] == 0, m);
    idle(2);                               /* let go */
    int steps = all ? 15 : 1;
    for (int i = 0; i < steps; i++) control();
    idle(2);
    if (r == USB_SAVE_FAILED) {
        snprintf(m, sizeof m, "%s: failed save leaves the old map on the pad", name);
        CHECK(!memcmp(fabric, orig, 64), m);
        snprintf(m, sizeof m, "%s: the message says nothing changed", name);
        CHECK(shows("Could not save: no change"), m);
        char up[16];
        snprintf(up, sizeof up, "%02X%02X%02X%02X", orig[0], orig[1], orig[2], orig[3]);
        snprintf(m, sizeof m, "%s: the table shows the old Up (%s)", name, up);
        CHECK(shows(up), m);
        pads_close();
        snprintf(m, sizeof m, "%s: closing keeps the old map", name);
        CHECK(!memcmp(fabric, orig, 64), m);
    } else if (r == USB_SAVE_NOT_LIVE) {
        snprintf(m, sizeof m, "%s: stored but not written: says so", name);
        CHECK(shows("Stored; the pad gets it at the next launch") && !shows("no change"), m);
        snprintf(m, sizeof m, "%s: stored but not written: old map not put back", name);
        CHECK(memcmp(fabric, orig, 64) != 0, m);
        snprintf(m, sizeof m, "%s: stored but not written: the table shows the learned Up", name);
        CHECK(shows("81000000"), m);
        pads_close();
    } else {
        snprintf(m, sizeof m, "%s: saved map on the pad", name);
        CHECK(memcmp(fabric, orig, 64) && fabric[0] == 0x81, m);
        CHECK(shows("Saved"), "saved message");
        pads_close();
    }
    printf("  %s done\n", name);
}

static void remap_tests(void)
{
    for (int i = 0; i < 16; i++) {
        orig[i * 4] = 0x81 + i / 8;
        orig[i * 4 + 1] = orig[i * 4 + 3] = 0;
        orig[i * 4 + 2] = i % 8;
    }
    layout = PADLAYOUT_DEFAULT;
    for (int i = 0; i < 15; ++i) {
        /* X/Y and Start/Select have different ask order from their USB bits. */
        const int bits[] = {0,1,2,3,4,5,6,7,10,11,8,9,12,13,14};
        int src = bits[i], other = bits[(i+1)%15];
        memcpy(fabric, orig, 64);
        save_r = USB_SAVE_OK;
        to_table(false);
        for (int j = 0; j <= i; ++j) press(BIT(USB_PAD_DOWN));
        press(BIT(USB_PAD_A));
        n_learned = other;
        control();
        uint8_t want[64];
        memcpy(want, orig, 64);
        memcpy(want + src*4, orig + other*4, 4);
        memcpy(want + other*4, orig + src*4, 4);
        CHECK(!memcmp(fabric, want, 64) && shows("Swapped"), "single edit swaps exactly two assignments");
        pads_close();
    }
    memcpy(fabric, orig, 64);
    to_table(false);
    press(BIT(USB_PAD_A));
    n_learned = 0;
    control();
    n_learned = 0;
    control();
    CHECK(shows("Already used by Up") && shows("Press:  Down"), "Learn all retries a duplicate");
    press(BIT(USB_PAD_B));
    CHECK(!memcmp(fabric, orig, 64), "cancelling a duplicate restores the live layout");
    pads_close();

    /* An unassigned row must not steal the only confirm button. */
    memset(fabric + USB_PAD_X*4, 0, 4);
    to_table(false);
    for (int i=0;i<7;i++) press(BIT(USB_PAD_DOWN));
    press(BIT(USB_PAD_A));
    n_learned = USB_PAD_A;
    control();
    CHECK(shows("Remap A first"), "empty X cannot take A");
    press(BIT(USB_PAD_B));
    CHECK(!memcmp(fabric+USB_PAD_A*4, orig+USB_PAD_A*4, 4), "A remains assigned");
    pads_close();
    memcpy(fabric, orig, 64);
    /* Start with X blank. Take Y's button, then move the left shoulder
     * to the now empty Y. No extra unbind step or duplicate owner. */
    memset(fabric + USB_PAD_X*4, 0, 4);
    to_table(false);
    for (int i=0;i<7;i++) press(BIT(USB_PAD_DOWN));
    press(BIT(USB_PAD_A));
    n_learned = USB_PAD_Y;
    control();
    CHECK(shows("Set X, cleared Y") && !memcmp(fabric+24, orig+28, 4) && !fabric[28], "X takes Y");
    press(BIT(USB_PAD_DOWN));
    press(BIT(USB_PAD_A));
    n_learned = USB_PAD_L;
    control();
    CHECK(shows("Set Y, cleared L shoulder") && !memcmp(fabric+28, orig+32, 4) && !fabric[32],
          "Y takes left shoulder");
    press(BIT(USB_PAD_UP));
    press(BIT(USB_PAD_A));
    n_learned = USB_PAD_L;
    control();
    CHECK(!memcmp(fabric+24,orig+32,4) && !memcmp(fabric+28,orig+28,4), "X swaps with Y after move");
    pads_close();
    memcpy(fabric,orig,64);
    /* Both buttons are Back. Only the D-pad is available. */
    memcpy(fabric+16, fabric+20, 4);
    pads_open(false);
    idle(2);
    press(BIT(USB_PAD_DOWN)); press(BIT(USB_PAD_DOWN));
    press(BIT(USB_PAD_DOWN));
    CHECK(shows("Reset P1: hold Right 3s") && shows("Keeps directions and A/B only"),
          "directions alone reach reset in Controllers");
    uint16_t r = BIT(USB_PAD_RIGHT);
    pads_service(r,r,now);
    pads_service(r,0,now+=2999999);
    CHECK(!resets && shows("Keep holding Right... 1"), "no early reset");
    idle(2);
    pads_service(r,r,++now);
    pads_service(r,0,now+=1000000);
    CHECK(!resets && shows("Keep holding Right... 2"), "release cancels");
    pads_service(r,0,now+=2000000);
    pads_service(r,0,now+=4000000);
    uint8_t basic[64]={0};
    memcpy(basic,orig,24);
    CHECK(resets==1 && !memcmp(fabric,basic,64), "three seconds restores only navigation once");
    pads_close();
    layout=PADLAYOUT_DEFAULT;
    to_table(true);
    for (int i=0;i<3;i++) press(BIT(USB_PAD_UP));
    pads_service(r,r,now);
    pads_service(r,0,now+=4000000);
    CHECK(resets==1 && !shows("Reset P1"), "inherited mapping protected from in-game reset");
    pads_close();
    layout=PADLAYOUT_CORE;
    to_table(true);
    for(int i=0;i<3;i++) press(BIT(USB_PAD_UP));
    pads_service(r,r,now);
    pads_service(r,0,now+=3000000);
    CHECK(resets==2 && !memcmp(fabric,orig,64), "alternate still restores its automatic mapping");
    pads_close();
    layout=PADLAYOUT_DEFAULT;
    to_table(false);
    press(BIT(USB_PAD_UP)); press(BIT(USB_PAD_UP));
    CHECK(shows("Reset to basics"), "table reset labeled");
    press(BIT(USB_PAD_A));
    CHECK(resets==3 && !memcmp(fabric,basic,64), "table reset matches direct reset");
    pads_close();
}

int main(void)
{
    remap_tests();
    run("one row, save fails", false, false, USB_SAVE_FAILED);
    run("learn all, save fails", false, true, USB_SAVE_FAILED);
    run("one row, saved", false, false, USB_SAVE_OK);
    run("learn all, saved", false, true, USB_SAVE_OK);
    run("one row, stored, not written", false, false, USB_SAVE_NOT_LIVE);
    run("learn all, stored, not written", false, true, USB_SAVE_NOT_LIVE);
    layout = PADLAYOUT_CORE;               /* in a game, on the core's own layout */
    run("in game, own layout, one row, save fails", true, false, USB_SAVE_FAILED);
    run("in game, own layout, learn all, save fails", true, true, USB_SAVE_FAILED);
    run("in game, own layout, one row, stored, not written", true, false, USB_SAVE_NOT_LIVE);
    /* the layout row, in a game: two up from Learn all (it wraps past Back) */
    static const struct { int from; usb_save_t r; const char *want; } lr[] = {
        {PADLAYOUT_DEFAULT, USB_SAVE_OK, "This core has its own layout now"},
        {PADLAYOUT_DEFAULT, USB_SAVE_FAILED, "Could not save a layout for this core"},
        {PADLAYOUT_DEFAULT, USB_SAVE_NOT_LIVE, "Stored; the pad gets it at the next launch"},
        {PADLAYOUT_CORE, USB_SAVE_OK, "Back to the default layout"},
        {PADLAYOUT_CORE, USB_SAVE_FAILED, "Could not delete this core's layout"},
        {PADLAYOUT_CORE, USB_SAVE_NOT_LIVE, "Stored; the pad gets it at the next launch"},
    };
    for (unsigned i = 0; i < sizeof lr / sizeof lr[0]; i++) {
        layout = lr[i].from, lay_r = lr[i].r;
        to_table(true);
        to_layout_row();
        press(BIT(USB_PAD_A));
        char m[120];
        snprintf(m, sizeof m, "layout row %u: \"%s\"", i, lr[i].want);
        CHECK(shows(lr[i].want), m);
        pads_close();
    }
    lay_r = USB_SAVE_OK;
    layout = PADLAYOUT_DEFAULT;            /* in a game on the default: learning refused, the pad untouched */
    for (int i = 0; i < 64; i++) orig[i] = (uint8_t)(0x40 + i);
    memcpy(fabric, orig, 64);
    to_table(true);
    press(BIT(USB_PAD_A));
    CHECK(!memcmp(fabric, orig, 64) && shows("Choose a layout for this core only first"), "in game on the default: no learning");
    pads_close();
    /* inputs not in use: listed under the devices, with the generic help line; A on one does nothing */
    pads_open(false);
    idle(1);
    CHECK(shows("Left/Right: player") && !shows("not in use"), "no issues: the usual help line");
    pads_close();
    n_iss = 2;
    pads_open(false);
    idle(1);
    CHECK(shows("NVIDIA Controller") && shows(": not in use"), "issue row: the device by name");
    CHECK(shows("USB device 0955:7214"), "issue row without a name: its IDs");
    CHECK(shows("Some USB devices are not in use: details on the web page"), "issues: the generic help line");
    press(BIT(USB_PAD_DOWN));
    press(BIT(USB_PAD_A));
    CHECK(pads_is_open() && shows("Swap players"), "A on an issue row: nothing happens");
    pads_close();
    n_iss = 0;
    printf(fails ? "FAILED: %d\n" : "PASS\n", fails);
    return fails != 0;
}
