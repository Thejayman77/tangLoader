/* In-game menu (fabric/osd, docs/OSD.md). When a core with an OSD (register
 * 0x900 = 1) raises the platform hotkey, the menu task opens this: the core is
 * paused (core_ctrl[1]) and shows the window (core_ctrl[2]). Navigation comes
 * from the USB pads/keyboards through the fabric press latch.
 * Items: Resume, Save state, Load state (cores with save states, state.c),
 * Volume, Picture, Scaling, Overscan (when the core has them), the core's own
 * options (coreopt.c), Controllers (pads.c), Reset game, Exit to menu. Items
 * a core lacks are left out and the rest close up; the list scrolls when it
 * is longer than the window.
 * Everything here runs inside an ops session (menu task poll), except the
 * card work of the save-state screens: osd_service returns OSD_WORK and the
 * menu task calls osd_work() after its session.
 */
#include "osd.h"

/* Display strings are cut to the window on purpose. */
#pragma GCC diagnostic ignored "-Wformat-truncation"

#include <stdio.h>
#include <string.h>

#include "cardfs.h"
#include "coreopt.h"
#include "esp_timer.h"
#include "pads.h"
#include "picture.h"
#include "save.h"
#include "shell.h"
#include "state.h"
#include "usb.h"
#include "volume.h"

#define COLS 32
#define ROWS 14
#define OSD_ADDR 0x800000
#define CTRL_PAUSE 0x2
#define CTRL_SHOW 0x4

#define A_TITLE 0x1F /* white on blue */
#define A_BODY 0x17  /* grey on blue */
#define A_NAME 0x1E  /* yellow on blue */
#define A_SEL 0x30   /* black on cyan */
#define A_HELP 0x13  /* cyan on blue */

enum { IT_RESUME, IT_SAVE, IT_LOAD, IT_VOLUME, IT_ASPECT, IT_SCALE, IT_OSCAN, IT_CTRL, IT_CLEARHS, IT_RESET, IT_EXIT, IT_N };
static const char *s_items[IT_N] = {"Resume",   "Save state",  "Load state", "Volume",            "Picture",   "Scaling",
                                    "Overscan", "Controllers", "Clear high scores", "Reset game", "Exit to menu"};
static bool s_clear_arm; /* Clear high scores chosen once: A again clears */
#define CLEAR_ASK " Sure? Press A again to clear" /* fits the 32 columns */
static int s_ss = -1; /* state_support(): -1 none, 0 not this game, 1 yes */
static bool shown(int i)
{
    if (i == IT_ASPECT || i == IT_SCALE || i == IT_OSCAN) return picture_present();
    if (i == IT_SAVE || i == IT_LOAD) return s_ss >= 0;
    if (i == IT_CTRL) return usb_info()->state != USB_ST_NOBLOCK; /* no tangLoader USB block (DOSPGA: its own USB host) */
    if (i == IT_CLEARHS) return save_is_arcade(); /* a game whose board kept its high scores (an arcade save) */
    return true;
}

/* The list as shown: built-in items the core has, its own options before
 * Controllers. Rows LIST_R0.. of the window, LIST_ROWS at a time. */
#define IT_OPT 100
#define LIST_R0 3
#define LIST_ROWS 10
typedef struct {
    uint8_t it;  /* IT_* or IT_OPT */
    uint8_t opt; /* IT_OPT: coreopt index */
} ent_t;
static ent_t s_list[IT_N + COREOPT_MAX];
static int s_nl, s_top;
static void build_list(void)
{
    s_nl = 0;
    for (int i = 0; i < IT_N; i++) {
        if (i == IT_CTRL)
            for (int k = 0; k < coreopt_count(); k++) s_list[s_nl++] = (ent_t){IT_OPT, (uint8_t)k};
        if (shown(i)) s_list[s_nl++] = (ent_t){(uint8_t)i, 0};
    }
}

/* save-state screens: a two-row strip at the bottom (tl_osd register 0x901),
 * the slot's picture above it, not dimmed */
#define OSD_MODE 0x901
#define STRIP_ON 0x82
#define BLANK 0x40 /* OSD v3: black outside the window (an empty slot) */
enum { M_LIST, M_SLOTS, M_CONFIRM, M_CONT };
enum { W_NONE, W_SCAN, W_PREVIEW, W_SAVE, W_LOAD, W_GAMEOPT };
enum { AF_NONE, AF_LIST, AF_CLOSE };
static int s_mode, s_work, s_after;
static bool s_saving;      /* M_SLOTS: saving (else loading) */
static int s_slot;         /* 0 auto, 1..4 */
static bool s_blank_ok;    /* the core can black out the picture (OSD v3) */
static bool s_blank;       /* the picture is blacked out (BLANK set) */
static bool s_nopic;       /* the selected slot's picture could not be shown */
static state_slot_t s_slots[STATE_SLOTS];
static char s_note[64];    /* row 2 of the list, or the strip's second row */
static bool s_redraw;      /* card work done: show its result */
static volatile uint16_t s_inject;  /* console: presses for the next poll */
static volatile bool s_inject_open;

void osd_inject(uint16_t bits, bool open)
{
    s_inject |= bits;
    if (open) s_inject_open = true;
}

bool osd_take_open(void)
{
    bool o = s_inject_open;
    s_inject_open = false;
    return o;
}

static uint8_t s_scr[ROWS][COLS * 2];
static bool s_open;
static int s_sel; /* index into s_list */
static int cur_it(void) { return s_sel < s_nl ? s_list[s_sel].it : -1; }
static char s_core[24], s_rom[64];
static uint16_t s_prev;
static int64_t s_rep;

static void put(int r, int c, const char *t, uint8_t a, int w)
{
    for (int i = 0; i < w && c + i < COLS; i++) {
        unsigned char ch = *t ? (unsigned char)*t++ : ' ';
        s_scr[r][(c + i) * 2] = ch >= 0x80 ? '?' : ch;
        s_scr[r][(c + i) * 2 + 1] = a;
    }
}

static void pads_put(int r, int c, const char *t, int a, int w)
{
    static const uint8_t attr[] = {A_BODY, A_SEL, A_TITLE, A_HELP, A_NAME};
    if (r >= 0 && r < ROWS) put(r, c, t, attr[a], w);
}

static void render(void)
{
    for (int r = 0; r < ROWS; r++) put(r, 0, "", A_BODY, COLS);
    char t[48];
    put(0, 0, " tangLoader", A_TITLE, COLS);
    snprintf(t, sizeof t, "%s ", s_core);
    put(0, COLS - (int)strlen(t), t, A_TITLE, (int)strlen(t));
    snprintf(t, sizeof t, " %s", s_rom);
    put(1, 0, t, A_NAME, COLS);
    if (s_mode != M_LIST) { /* the strip: rows 0 and 1 only */
        for (int r = 0; r < 2; r++) put(r, 0, "", A_BODY, COLS);
        char age[24] = "";
        if (s_slots[s_slot].used) state_age(s_slots[s_slot].time, age, sizeof age);
        char slot[16];
        if (s_slot == STATE_AUTO) snprintf(slot, sizeof slot, "Auto");
        else snprintf(slot, sizeof slot, "Slot %d", s_slot);
        if (s_mode == M_CONT) snprintf(t, sizeof t, " Continue where you left off?");
        else if (s_mode == M_CONFIRM) snprintf(t, sizeof t, " Save over %s?", slot);
        else snprintf(t, sizeof t, " %s  \x11 %-6s \x10  %s", s_saving ? "Save" : "Load", slot,
                          s_slots[s_slot].used ? (age[0] ? age : "saved") : "empty");
        put(0, 0, t, A_TITLE, COLS);
        if (s_work == W_SAVE || s_work == W_LOAD)
            put(1, 0, s_work == W_SAVE ? " Saving..." : " Loading...", A_NAME, COLS);
        else if (s_note[0])
            put(1, 0, s_note, A_NAME, COLS);
        else if (s_mode == M_CONT)
            put(1, 0, " A yes   B no (start over)", A_HELP, COLS);
        else if (s_mode == M_CONFIRM)
            put(1, 0, " A yes   B no", A_HELP, COLS);
        else
            put(1, 0, s_saving ? " \x11\x10 slot   A save   B back" : " \x11\x10 slot   A load   B back", A_HELP, COLS);
        return;
    }
    if (s_note[0]) put(2, 0, s_note, A_NAME, COLS);
    else if (cur_it() == IT_OPT && coreopt_get(s_list[s_sel].opt) && coreopt_get(s_list[s_sel].opt)->game)
        put(2, 0, " This game; applies on restart", A_NAME, COLS);
    if (pads_is_open()) {
        pads_render(pads_put, COLS, ROWS, 2);
        return;
    }
    int p = picture_get();
    if (s_sel < s_top) s_top = s_sel;
    if (s_sel >= s_top + LIST_ROWS) s_top = s_sel - LIST_ROWS + 1;
    for (int r = 0; r < LIST_ROWS && s_top + r < s_nl; r++) {
        int k = s_top + r, i = s_list[k].it;
        uint8_t a = k == s_sel ? A_SEL : A_BODY;
        if (i == IT_OPT) {
            const coreopt_t *o = coreopt_get(s_list[k].opt);
            const char *v = o ? o->val[o->cur] : "?";
            int l = (int)strlen(v), pl = (7 - l) / 2;
            snprintf(t, sizeof t, "   %-17s< %*s%-*s >", o ? o->label : "?", pl + l, v, 7 - pl - l, "");
        } else if (i == IT_VOLUME) {
            int v = volume_get();
            if (v) snprintf(t, sizeof t, "   Volume       < %2d  %+3d dB >", v, (v - 24) * 2);
            else snprintf(t, sizeof t, "   Volume       < %2d   mute  >", v);
        } else if (i == IT_ASPECT)
            snprintf(t, sizeof t, "   Picture      < %s  >", (p & PIC_WIDE) ? "Stretch" : (p & PIC_43) ? "  4:3  " : "  8:7  ");
        else if (i == IT_SCALE)
            snprintf(t, sizeof t, "   Scaling      <  %s  >", (p & PIC_SHARP) ? "Sharp " : "Smooth");
        else if (i == IT_OSCAN)
            snprintf(t, sizeof t, "   Overscan     <  %s  >", (p & PIC_HIDE_OS) ? " Hide " : " Show ");
        else if ((i == IT_SAVE || i == IT_LOAD) && s_ss == 0)
            snprintf(t, sizeof t, "   %-11s (not this game)", s_items[i]);
        else
            snprintf(t, sizeof t, "   %s", s_items[i]);
        put(LIST_R0 + r, 0, t, a, COLS);
    }
    if (s_top > 0) put(LIST_R0, COLS - 1, "\x1e", A_HELP, 1);                       /* more above */
    if (s_top + LIST_ROWS < s_nl) put(LIST_R0 + LIST_ROWS - 1, COLS - 1, "\x1f", A_HELP, 1); /* more below */
    put(ROWS - 1, 0, " \x18\x19 move \x11\x10 set A choose B back", A_HELP, COLS);
}

static bool flush(void)
{
    if (s_mode != M_LIST) return shell_stream_to_core(OSD_ADDR, s_scr[0], 2 * COLS * 2);
    for (int r = 0; r < ROWS; r += 4) { /* 4 rows (256 bytes) per stream */
        int n = ROWS - r < 4 ? ROWS - r : 4;
        uint8_t buf[4 * COLS * 2];
        memcpy(buf, s_scr[r], n * COLS * 2);
        if (!shell_stream_to_core(OSD_ADDR + r * COLS * 2, buf, n * COLS * 2)) return false;
    }
    return true;
}

/* the window as text (console osdkey) */
void osd_dump(void)
{
    if (!s_open) {
        printf("osd: closed\n");
        return;
    }
    for (int r = 0; r < ROWS; r++) {
        char line[COLS + 1];
        for (int c = 0; c < COLS; c++) {
            unsigned char ch = s_scr[r][c * 2];
            line[c] = ch == 0x1E ? '^' : ch == 0x1F ? 'v' : ch == 0x10 ? '>' : ch == 0x11 ? '<' : ch == 0x18 ? '^' : ch == 0x19 ? 'v'
                    : ch >= 32 && ch < 127 ? (char)ch : '.';
        }
        line[COLS] = 0;
        printf("osd |%s|%s\n", line, s_scr[r][1] == A_SEL || (r >= LIST_R0 && s_scr[r][7] == A_SEL) ? " <-" : "");
    }
}

bool osd_present(void) { return shell_version() >= 3 && shell_creg_r8(0x900) >= 1; }

bool osd_open(const char *core, const char *rom)
{
    snprintf(s_core, sizeof s_core, "%s", core);
    snprintf(s_rom, sizeof s_rom, "%s", rom);
    printf("osd: open: %s, %s\n", s_core, s_rom);
    s_sel = 0;
    s_mode = M_LIST;
    s_work = W_NONE;
    s_after = AF_NONE;
    s_note[0] = 0;
    s_clear_arm = false;
    if (save_unsaved()) /* the last card write failed: said until one succeeds */
        snprintf(s_note, sizeof s_note, save_is_arcade() ? " High scores not saved" : " Game save not saved");
    s_ss = state_support();
    uint32_t st = 0;
    coreopt_load(shell_cmd(SH_STATUS, 0, &st) ? (int)((st >> 24) & 0xFF) : -1); /* the core's own options, as set now */
    build_list();
    s_top = 0;
    s_blank_ok = shell_creg_r8(0x900) >= 3;
    s_blank = false;
    shell_creg_w8(OSD_MODE, 0);
    s_prev = 0xFFFF; /* buttons still held from the hotkey count as held, not pressed */
    uint8_t pr[6];
    shell_creg_read(0x024, pr, 6); /* drop presses latched before the menu opened */
    render();
    if (!flush()) return false;
    if (!shell_cmd(SH_CORE_CTRL, CTRL_PAUSE | CTRL_SHOW, NULL)) return false;
    s_open = true;
    return true;
}

void osd_close(void)
{
    pads_close();
    if (s_mode != M_LIST) {
        state_put_live();
        shell_creg_w8(OSD_MODE, 0);
        s_mode = M_LIST;
    }
    state_drop_live();
    shell_cmd(SH_CORE_CTRL, 0, NULL);
    shell_cmd(SH_FLAGS_CLR, 1, NULL);
    s_open = false;
}

bool osd_is_open(void) { return s_open; }
void osd_forget(void)
{
    s_open = false;
    s_ss = -1;
    s_mode = M_LIST;
    s_work = W_NONE;
    state_drop_live();
}

/* into / out of the save-state strip (inside the session) */
static osd_action_t enter_slots(bool saving)
{
    s_saving = saving;
    s_mode = M_SLOTS;
    s_note[0] = 0;
    s_slot = saving ? 1 : 0;
    s_nopic = false;
    if (!saving) state_grab_live(); /* loading shows each slot's picture; saving shows the game */
    shell_creg_w8(OSD_MODE, STRIP_ON);
    s_work = W_SCAN;
    render();
    flush();
    return OSD_WORK;
}

static void leave_slots(void)
{
    state_put_live();
    state_drop_live();
    shell_creg_w8(OSD_MODE, 0);
    s_blank = false;
    s_mode = M_LIST;
    s_prev = 0xFFFF;
}

bool osd_open_continue(const char *core, const char *rom)
{
    if (!osd_open(core, rom)) return false;
    if (s_ss != 1) return true;
    s_mode = M_CONT;
    s_slot = STATE_AUTO;
    s_nopic = false;
    state_grab_live();
    shell_creg_w8(OSD_MODE, STRIP_ON);
    s_work = W_SCAN;
    render();
    flush();
    return true;
}

bool osd_auto_save_wanted(void) { return s_ss == 1; }
bool osd_has_work(void) { return s_open && s_work != W_NONE; }

/* Outside the session: the card work osd_service asked for. */
void osd_work(const char *rom)
{
    char msg[160];
    int w = s_work;
    if (w == W_NONE) return;
    bool ok = true;
    if (w == W_SCAN) {
        ok = state_scan(rom, s_slots, msg, sizeof msg);
        if (s_mode == M_SLOTS && !s_saving && !s_slots[0].used) /* load: start on the newest used slot */
            for (int i = 1; i < STATE_SLOTS; i++)
                if (s_slots[i].used && (!s_slots[s_slot].used || s_slots[i].time > s_slots[s_slot].time)) s_slot = i;
        if (s_mode == M_CONT && !s_slots[STATE_AUTO].used) s_after = AF_CLOSE;
        if (ok) w = W_PREVIEW;
    }
    if (w == W_PREVIEW && s_mode == M_SLOTS && s_saving) w = W_NONE; /* saving: the game's own screen stays */
    if (w == W_PREVIEW) {
        ok = state_preview(rom, s_slots[s_slot].used ? s_slot : -1, msg, sizeof msg);
        s_nopic = !ok; /* no picture to show: black, as an empty slot */
    }
    if (w == W_SAVE) {
        ok = state_save(rom, s_slot, msg, sizeof msg);
        snprintf(s_note, sizeof s_note, ok ? " Saved to slot %d" : " Save FAILED (see console)", s_slot);
        if (ok) s_after = AF_LIST;
    }
    if (w == W_GAMEOPT) { /* a per-game option changed: the ROM's options file */
        static char text[512];
        coreopt_game_text_now(text, sizeof text);
        ok = card_gameopt_write(rom, coreopt_core(), text, msg, sizeof msg);
        snprintf(s_note, sizeof s_note, ok ? " Saved; applies on restart" : " Not saved (see console)");
    }
    if (w == W_LOAD) {
        ok = state_load(rom, s_slot, msg, sizeof msg);
        if (ok) s_after = AF_CLOSE;
        else snprintf(s_note, sizeof s_note, " Load failed: %.40s", msg);
    }
    if (!ok) printf("osd: state: %s\n", msg);
    s_work = W_NONE;
    s_redraw = true;
}

/* Loading, on an empty slot: show black instead of putting the live screen
 * back (that is a slow write; the black is one register) */
static bool blank_wanted(void)
{
    return s_blank_ok && ((s_mode == M_SLOTS && !s_saving) || s_mode == M_CONT) && (!s_slots[s_slot].used || s_nopic);
}

/* steps: slot moves from Left/Right (one per counted press, presses made
 * while a preview was loading included) */
static osd_action_t service_slots(uint16_t down, int steps)
{
    if (s_after == AF_CLOSE) { /* loaded (or nothing to continue): back to the game */
        s_after = AF_NONE;
        if (s_mode == M_CONT) state_put_live();
        shell_creg_w8(OSD_MODE, 0);
        s_blank = false;
        s_mode = M_LIST;
        osd_close();
        return OSD_NONE;
    }
    if (s_after == AF_LIST) {
        s_after = AF_NONE;
        leave_slots();
        render();
        flush();
        return OSD_NONE;
    }
    bool redraw = s_redraw;
    s_redraw = false;
    const uint16_t lr = (1 << USB_PAD_LEFT) | (1 << USB_PAD_RIGHT);
    const uint16_t ok = (1 << USB_PAD_A) | (1 << USB_PAD_START);
    if (s_mode == M_SLOTS && (down & lr)) {
        int lo = s_saving ? 1 : 0, cnt = STATE_SLOTS - lo;
        s_slot = lo + ((s_slot - lo + steps) % cnt + cnt) % cnt;
        s_note[0] = 0;
        s_nopic = false;
        if (!blank_wanted()) s_work = W_PREVIEW; /* a picture to show (it stays black until loaded) */
        if (s_work == W_PREVIEW && s_blank_ok && !s_blank && state_previews_held()) { /* black at once: never the live game between slots */
            s_blank = true;
            shell_creg_w8(OSD_MODE, STRIP_ON | BLANK);
        }
    } else if (down & (1 << USB_PAD_B)) {
        s_note[0] = 0;
        if (s_mode == M_CONFIRM) s_mode = M_SLOTS;
        else if (s_mode == M_CONT) { /* start over: the game as launched */
            leave_slots();
            osd_close();
            return OSD_NONE;
        } else {
            leave_slots();
            redraw = true;
        }
    } else if (down & ok) {
        s_note[0] = 0;
        if (s_mode == M_CONFIRM) s_mode = M_SLOTS, s_work = W_SAVE;
        else if (s_mode == M_CONT) s_work = W_LOAD;
        else if (s_saving) {
            if (s_slots[s_slot].used) s_mode = M_CONFIRM;
            else s_work = W_SAVE;
        } else if (s_slots[s_slot].used)
            s_work = W_LOAD;
        else
            snprintf(s_note, sizeof s_note, " Slot %d is empty", s_slot);
    }
    if (s_work == W_NONE && blank_wanted() != s_blank) { /* empty slot: black; a loaded picture: shown */
        s_blank = !s_blank;
        shell_creg_w8(OSD_MODE, STRIP_ON | (s_blank ? BLANK : 0));
    }
    if (redraw || down) {
        render();
        flush();
    }
    return s_work != W_NONE ? OSD_WORK : OSD_NONE;
}

osd_action_t osd_service(bool hotkey_again)
{
    if (!s_open) return OSD_NONE;
    if (s_work != W_NONE) return OSD_WORK; /* card work still to do */
    if (hotkey_again && s_mode == M_LIST) { /* the hotkey toggles the menu */
        osd_close();
        return OSD_NONE;
    }
    uint8_t pr[6] = {0};
    uint8_t lv[4] = {0, 0, 0, 0};
    if (!shell_creg_read(0x024, pr, 6) || !shell_creg_read(0x020, lv, 4)) return OSD_NONE;
    pr[0] |= s_inject & 0xFF, pr[1] |= s_inject >> 8;
    s_inject = 0;
    uint16_t held = (lv[0] | lv[1] << 8) | (lv[2] | lv[3] << 8);
    if (s_mode != M_LIST) {
        uint16_t d = (pr[0] | pr[1] << 8) | (held & ~s_prev);
        if (s_prev == 0xFFFF) d = 0;
        s_prev = held;
        if (s_after != AF_NONE) d = 0;
        int n_l = usb_press_n(pr, USB_PAD_LEFT), n_r = usb_press_n(pr, USB_PAD_RIGHT);
        int steps = ((d >> USB_PAD_RIGHT) & 1 ? (n_r > 1 ? n_r : 1) : 0) - ((d >> USB_PAD_LEFT) & 1 ? (n_l > 1 ? n_l : 1) : 0);
        return service_slots(d, steps);
    }
    if (pads_is_open()) {
        bool rd = pads_service(held, pr[0] | pr[1] << 8);
        if (!pads_is_open()) s_prev = 0xFFFF, rd = true; /* back to the list: wait for new presses */
        if (rd) {
            render();
            flush();
        }
        return OSD_NONE;
    }
    uint16_t down = (pr[0] | pr[1] << 8) | (held & ~s_prev);
    if (s_prev == 0xFFFF) down = 0; /* first poll after opening: only new presses from here on */
    s_prev = held;
    int64_t now = esp_timer_get_time();
    /* repeat for held up/down/left/right */
    const uint16_t dirs = (1 << USB_PAD_UP) | (1 << USB_PAD_DOWN) | (1 << USB_PAD_LEFT) | (1 << USB_PAD_RIGHT);
    if (down & dirs) s_rep = now + 400000;
    else if ((held & dirs) && now >= s_rep) {
        down |= held & dirs;
        s_rep = now + 120000;
    }
    bool redraw = false;
    osd_action_t act = OSD_NONE;
    /* quick taps between two polls each count (fabric press counts) */
    int n_up = usb_press_n(pr, USB_PAD_UP), n_dn = usb_press_n(pr, USB_PAD_DOWN);
    int n_l = usb_press_n(pr, USB_PAD_LEFT), n_r = usb_press_n(pr, USB_PAD_RIGHT);
    if (s_nl && (down & (1 << USB_PAD_UP))) {
        for (int i = n_up > 1 ? n_up : 1; i; i--) s_sel = (s_sel + s_nl - 1) % s_nl;
        redraw = true;
    }
    if (s_nl && (down & (1 << USB_PAD_DOWN))) {
        for (int i = n_dn > 1 ? n_dn : 1; i; i--) s_sel = (s_sel + 1) % s_nl;
        redraw = true;
    }
    if (s_clear_arm && (down & ((1 << USB_PAD_UP) | (1 << USB_PAD_DOWN)))) { /* moved away: not cleared */
        s_clear_arm = false;
        if (!strcmp(s_note, CLEAR_ASK)) s_note[0] = 0;
    }
    int it = cur_it();
    /* Picture cycles 8:7 -> 4:3 -> Stretch (Left goes back); Scaling flips.
     * Left, Right or A change them. */
    const uint16_t chg = (1 << USB_PAD_LEFT) | (1 << USB_PAD_RIGHT) | (1 << USB_PAD_A) | (1 << USB_PAD_START);
    if (it == IT_OPT && (down & chg)) { /* the core's option: Left back, Right or A on, wrapping */
        int k = s_list[s_sel].opt;
        const coreopt_t *o = coreopt_get(k);
        if (o) {
            int v = (o->cur + ((down & (1 << USB_PAD_LEFT)) ? o->nval - 1 : 1)) % o->nval;
            coreopt_result_t r = coreopt_set(k, v);
            if (r == COREOPT_FAILED) snprintf(s_note, sizeof s_note, " The core did not take that");
            else if (r == COREOPT_APPLIED) snprintf(s_note, sizeof s_note, " Changed, but not saved for next time");
            else if (r == COREOPT_GAME) s_work = W_GAMEOPT, s_note[0] = 0; /* this ROM's file, outside the session */
            else s_note[0] = 0;
        }
        redraw = true;
        down &= ~chg;
    }
    if ((it == IT_ASPECT || it == IT_SCALE || it == IT_OSCAN) && (down & chg)) {
        int p = picture_get();
        if (it == IT_SCALE) p ^= PIC_SHARP;
        else if (it == IT_OSCAN) p ^= PIC_HIDE_OS;
        else {
            int m = (p & PIC_WIDE) ? 2 : (p & PIC_43) ? 1 : 0;
            m = (m + ((down & (1 << USB_PAD_LEFT)) ? 2 : 1)) % 3;
            p = (p & (PIC_SHARP | PIC_HIDE_OS)) | (m == 2 ? PIC_WIDE : m == 1 ? PIC_43 : 0);
        }
        picture_set(p);
        redraw = true;
        down &= ~chg;
    }
    if (it == IT_VOLUME && (down & ((1 << USB_PAD_LEFT) | (1 << USB_PAD_RIGHT)))) {
        int v = volume_get() + ((down & (1 << USB_PAD_RIGHT)) ? (n_r > 1 ? n_r : 1) : -(n_l > 1 ? n_l : 1));
        if (v < 0) v = 0;
        if (v > 31) v = 31;
        volume_set(v);
        shell_creg_w8(0x800, (uint8_t)v); /* hear it now (the game is paused, but the next sound will show) */
        redraw = true;
    }
    if (down & (1 << USB_PAD_B)) {
        osd_close();
        return OSD_NONE;
    }
    if (down & ((1 << USB_PAD_A) | (1 << USB_PAD_START))) {
        switch (it) {
        case IT_RESUME: osd_close(); return OSD_NONE;
        case IT_CTRL:
            pads_open(true);
            redraw = true;
            break;
        case IT_SAVE:
        case IT_LOAD:
            if (s_ss == 1) return enter_slots(it == IT_SAVE);
            snprintf(s_note, sizeof s_note, " Save states: not for this game yet");
            redraw = true;
            break;
        case IT_CLEARHS:
            if (s_clear_arm) act = OSD_CLEARHS;
            else {
                s_clear_arm = true;
                snprintf(s_note, sizeof s_note, CLEAR_ASK);
                redraw = true;
            }
            break;
        case IT_RESET: act = OSD_RESET; break;
        case IT_EXIT: act = OSD_EXIT; break;
        default: break;
        }
    }
    if (act == OSD_EXIT && s_ss == 1) {
        /* keep the game paused for the automatic state; the menu core replaces it next */
        snprintf(s_note, sizeof s_note, " Saving where you are...");
        render();
        flush();
        s_open = false;
        return act;
    }
    if (act != OSD_NONE) {
        osd_close();
        return act;
    }
    if (redraw) {
        render();
        flush();
    }
    return OSD_NONE;
}
