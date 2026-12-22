/* Controllers screen: see pads.h and docs/USB.md (Controllers). */
#include "pads.h"

/* Display strings are cut to the window on purpose. */
#pragma GCC diagnostic ignored "-Wformat-truncation"

#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "padlayout.h"
#include "state.h"
#include "turbo.h"
#include "usb.h"
#include "usbclass.h"

#define BIT(b) (1u << (b))
#define DIRS (BIT(USB_PAD_UP) | BIT(USB_PAD_DOWN) | BIT(USB_PAD_LEFT) | BIT(USB_PAD_RIGHT))
#define HOLD_US 2000000 /* holding a control this long: skip (learn all) or none (one row) */
#define RESET_US 3000000
#define PICK_US 15000000

enum { ST_LIST, ST_PICK, ST_TABLE, ST_REL, ST_WAIT, ST_HOLD };
enum { R_DEV, R_ISSUE, R_SWAP, R_SETUP, R_RESET, R_TURBO, R_BACK };
#define MAX_ISSUE_ROWS 4
#define MAX_ROWS (4 + MAX_ISSUE_ROWS + 4 + 4) /* devices, issues, actions, pad resets */

static const struct {
    int bit;
    const char *name, *nes;
} s_ask[] = {
    {USB_PAD_UP, "Up", "D-pad"},          {USB_PAD_DOWN, "Down", "D-pad"},       {USB_PAD_LEFT, "Left", "D-pad"},
    {USB_PAD_RIGHT, "Right", "D-pad"},    {USB_PAD_A, "A", "A"},                 {USB_PAD_B, "B", "B"},
    {USB_PAD_X, "X", "turbo A"},          {USB_PAD_Y, "Y", "turbo B"},           {USB_PAD_SELECT, "Select", "Select"},
    {USB_PAD_START, "Start", "Start"},    {USB_PAD_L, "L shoulder", "-"},        {USB_PAD_R, "R shoulder", "-"},
    {USB_PAD_L2, "L trigger", "-"},       {USB_PAD_R2, "R trigger", "-"},        {USB_PAD_HOME, "Home", "opens the menu"},
};
#define N_ASK ((int)(sizeof s_ask / sizeof s_ask[0]))
/* set-up table rows: Learn all, the functions, Automatic layout, [in a game: this
 * core's layout], Back */
#define T_ALL 0
#define T_AUTO (N_ASK + 1)
#define T_LAY (N_ASK + 2)
static int t_back(void);
static int t_n(void);

static bool s_open, s_in_game, s_quiet, s_need_base, s_all, s_done;
static int s_st, s_sel, s_tsel;
static char s_msg[64];
static uint8_t s_base[4][64], s_cur[64], s_work[64], s_e[4];
static uint8_t s_before[64]; /* the live map when learning began: back on a failed save */
static const uint8_t s_blank[64];
static int s_slot, s_dev, s_row, s_learned;
static int64_t s_t0, s_rep, s_reset_start = -1;
static int s_seconds, s_conflict;
static uint16_t s_prev;
static char s_name[32];

/* In a game the layout row is there; the default is edited only from the main
 * menu, so while a game's core inherits it nothing here may change it. */
static int t_back(void) { return s_in_game ? N_ASK + 3 : N_ASK + 2; }
static int t_n(void) { return t_back() + 1; }
static bool inherits(void)
{
    usb_slot_t u;
    return s_in_game && usb_slot_get(s_slot, &u) && u.layout != PADLAYOUT_CORE;
}

/* list rows: one per device (its first slot), the inputs not in use
 * (usb_issues: the reason is on the web page), then the actions */
static usb_issue_t s_iss[MAX_ISSUE_ROWS];
static int rows_build(int *kind, int *arg)
{
    int n = 0;
    usb_slot_t u, v;
    for (int i = 0; i < 4; i++) {
        if (!usb_slot_get(i, &u)) continue;
        bool first = true;
        for (int j = 0; j < i; j++)
            if (usb_slot_get(j, &v) && v.dev == u.dev) first = false;
        if (first) kind[n] = R_DEV, arg[n++] = i;
    }
    int ni = usb_issues(s_iss, MAX_ISSUE_ROWS);
    for (int i = 0; i < ni; i++) kind[n] = R_ISSUE, arg[n++] = i;
    kind[n++] = R_SWAP;
    kind[n++] = R_SETUP;
    if (!s_in_game)
        for (int i = 0; i < 4; i++)
            if (usb_slot_get(i, &u) && u.can_setup) kind[n] = R_RESET, arg[n++] = i;
    if (s_in_game && turbo_present()) kind[n++] = R_TURBO;
    kind[n++] = R_BACK;
    return n;
}

static void read_rep(int slot, uint8_t *buf)
{
    int n = 0;
    memset(buf, 0, 64);
    usb_read_report(slot, buf, &n);
}

static void to_list(const char *msg)
{
    s_reset_start = -1;
    s_st = ST_LIST;
    s_quiet = true; /* nothing counts until every button is up */
    snprintf(s_msg, sizeof s_msg, "%s", msg ? msg : "");
}

static void to_table(const char *msg)
{
    s_reset_start = -1;
    s_st = ST_TABLE;
    s_quiet = true;
    snprintf(s_msg, sizeof s_msg, "%s", msg ? msg : "");
}

void pads_open(bool in_game)
{
    s_open = true;
    s_in_game = in_game;
    s_sel = 0;
    to_list(NULL);
}

static bool learning(void) { return s_st == ST_REL || s_st == ST_WAIT || s_st == ST_HOLD; }

void pads_close(void)
{
    if (s_open && learning()) usb_slot_map_write(s_slot, s_cur);
    s_open = false;
}

bool pads_is_open(void) { return s_open; }

static void start_pick(void)
{
    s_need_base = true; /* the at-rest reports are read once every button is up */
    s_quiet = true;     /* (the A that chose this is still held now) */
    s_st = ST_PICK;
    s_t0 = esp_timer_get_time();
    s_msg[0] = 0;
}

static void start_learn(bool all, int row)
{
    s_all = all;
    s_row = row;
    s_done = false;
    s_learned = 0;
    s_conflict = -1;
    memcpy(s_before, s_cur, 64);
    memcpy(s_work, s_blank, 64);
    usb_slot_map_write(s_slot, s_blank); /* the pad drives nothing while it is learned */
    s_st = ST_REL;
    s_msg[0] = 0;
}

/* A save that didn't store anything: the map from before learning goes back
 * on the pad (learning had blanked it) and in the table. */
static void unsaved(void)
{
    memcpy(s_cur, s_before, 64);
    usb_slot_map_write(s_slot, s_cur);
}

/* A layout change's message: done, nothing stored, or stored but a pad's map
 * not written (the layout reaches the pad at the next launch). */
static const char *said(usb_save_t r, const char *ok, const char *failed)
{
    return r == USB_SAVE_OK ? ok : r == USB_SAVE_FAILED ? failed : " Stored; the pad gets it at the next launch";
}

/* everything let go after a step: on to the next one, or done */
static void released(void)
{
    char m[64];
    if (!s_all && s_done) {
        usb_save_t r = usb_setup_save(s_slot, s_cur);
        if (r == USB_SAVE_FAILED) unsaved();
        if (s_conflict >= 0)
            snprintf(m, sizeof m, (s_before[s_ask[s_row].bit * 4] & 0x80) ? " Swapped %s and %s" : " Set %s, cleared %s",
                     s_ask[s_row].name, s_ask[s_conflict].name);
        else snprintf(m, sizeof m, " Saved");
        to_table(said(r, m, " Could not save: no change"));
    } else if (s_all && s_row >= N_ASK) {
        if (!s_learned) {
            usb_slot_map_write(s_slot, s_cur);
            to_table(" Nothing set: no change");
            return;
        }
        memcpy(s_cur, s_work, 64);
        usb_save_t r = usb_setup_save(s_slot, s_cur);
        if (r == USB_SAVE_FAILED) unsaved();
        snprintf(m, sizeof m, " Saved: %d set", s_learned);
        to_table(said(r, m, " Could not save: no change"));
    } else
        s_st = ST_WAIT;
}

/* Axis thresholds vary with travel. Compare the axis byte and direction,
 * not the threshold. Buttons and hat directions use their bit or mask. */
static bool same_control(const uint8_t *a, const uint8_t *b)
{
    if (!(a[0] & 0x80) || a[0] != b[0] || a[1] != b[1]) return false;
    int mode = a[1] & 15;
    if (mode == 1 || mode == 2 || mode == 4 || mode == 5) return true;
    return a[2] == b[2] && (mode == 0 || a[3] == b[3]);
}

/* A single-row edit moves the displaced assignment in the same save.
 * Learn all works on an empty map, so repeat the prompt on duplicates. */
static void step_done(bool held)
{
    uint8_t *map = s_all ? s_work : s_cur;
    uint8_t *dst = map + s_ask[s_row].bit * 4;
    if (!held) {
        for (int i = 0; i < N_ASK; ++i) {
            uint8_t *other = map + s_ask[i].bit * 4;
            if (i == s_row || !same_control(other, s_e)) continue;
            if (s_all) {
                snprintf(s_msg, sizeof s_msg, " Already used by %s", s_ask[i].name);
                return;
            }
            /* A blank row takes an occupied button by clearing its former
             * action. Never silently remove menu navigation in the process. */
            if (s_ask[i].bit <= USB_PAD_B && (!(dst[0] & 0x80) || same_control(dst, s_e))) {
                snprintf(s_msg, sizeof s_msg, " Remap %s first", s_ask[i].name);
                s_conflict = -1;
                return;
            }
            if (s_conflict < 0 || s_ask[i].bit <= USB_PAD_B) s_conflict = i;
        }
        if (s_conflict >= 0) {
            /* Old maps can have more than one owner. Move the displaced
             * control once and remove any remaining duplicate bindings. */
            for (int i = 0; i < N_ASK; ++i) {
                uint8_t *other = map + s_ask[i].bit * 4;
                if (i == s_row || !same_control(other, s_e)) continue;
                if (i == s_conflict && !same_control(dst, s_e)) memcpy(other, dst, 4);
                else memset(other, 0, 4);
            }
        }
        memcpy(dst, s_e, 4);
        s_learned++;
    } else if (!s_all) memset(dst, 0, 4);
    s_msg[0] = 0;
    if (s_all) s_row++;
    else s_done = true;
}

static void reset_layout(void)
{
    usb_save_t r = s_in_game ? usb_setup_forget(s_slot) : usb_setup_basics(s_slot);
    if (r != USB_SAVE_FAILED && !usb_read_map(s_slot, s_cur))
        to_list(" Reset saved, reopen setup");
    else to_table(said(r, s_in_game ? " Automatic layout restored" : " Reset to directions and A/B", " Could not change the layout"));
}

/* Consume only a deliberate hold on one pad. Releasing, moving,
 * changing devices or closing the screen cancels the countdown. */
static bool reset_hold(int slot, uint16_t held, uint16_t pressed, bool edge, int64_t now, bool *redraw)
{
    static int target;
    static usb_slot_t original;
    usb_slot_t u;
    if (slot < 0 || *redraw || held != BIT(USB_PAD_RIGHT) || (pressed & ~BIT(USB_PAD_RIGHT)) ||
        !usb_slot_get(slot, &u) || !u.can_setup) {
        if (s_reset_start >= 0) *redraw = true;
        s_reset_start = -1;
        return false;
    }
    if (edge || (pressed & BIT(USB_PAD_RIGHT))) {
        original = u;
        target = slot;
        s_reset_start = now;
        s_seconds = 3;
        s_msg[0] = 0;
        *redraw = true;
    } else if (s_reset_start >= 0) {
        int64_t elapsed = now - s_reset_start;
        if (target != slot || original.vid != u.vid || original.pid != u.pid || original.iface != u.iface ||
            original.dev != u.dev || original.layout != u.layout) {
            s_reset_start = -1;
            *redraw = true;
        } else if (elapsed >= RESET_US) {
            if (s_st == ST_LIST)
                to_list(said(usb_setup_basics(slot), " Reset to directions and A/B", " Reset failed, no change"));
            else reset_layout();
            *redraw = true;
        } else {
            int seconds = 3 - (int)(elapsed / 1000000);
            *redraw = seconds != s_seconds;
            s_seconds = seconds;
        }
    }
    return true;
}

bool pads_service(uint16_t held, uint16_t pressed, int64_t now)
{
    if (!s_open) return false;
    uint16_t down = pressed | (held & ~s_prev);
    bool right_edge = (held & ~s_prev & BIT(USB_PAD_RIGHT)) != 0;
    s_prev = held;
    if (s_quiet) {
        if (held) return false;
        s_quiet = false;
        down = 0;
    }
    if (down & DIRS) s_rep = now + 400000;
    else if ((held & DIRS) && now >= s_rep) {
        down |= held & DIRS;
        s_rep = now + 150000;
    }
    bool redraw = false;
    uint8_t cur[64], e[4];
    usb_slot_t u;
    const uint16_t ok_bits = BIT(USB_PAD_A) | BIT(USB_PAD_START);

    if (s_st == ST_LIST) {
        int kind[MAX_ROWS], arg[MAX_ROWS], n = rows_build(kind, arg);
        if (s_sel >= n) s_sel = n - 1;
        if (down & BIT(USB_PAD_UP)) s_sel = (s_sel + n - 1) % n, redraw = true;
        if (down & BIT(USB_PAD_DOWN)) s_sel = (s_sel + 1) % n, redraw = true;
        int k = kind[s_sel];
        if (reset_hold(k == R_RESET ? arg[s_sel] : -1, held, pressed, right_edge, now, &redraw))
            return redraw;
        bool lr = down & (BIT(USB_PAD_LEFT) | BIT(USB_PAD_RIGHT));
        bool ok = down & ok_bits;
        if (down & (BIT(USB_PAD_LEFT) | BIT(USB_PAD_RIGHT) | ok_bits | BIT(USB_PAD_B))) s_msg[0] = 0, redraw = true;
        if (redraw) s_msg[0] = 0;
        if ((lr || ok) && k == R_DEV && usb_slot_get(arg[s_sel], &u)) usb_set_player(arg[s_sel], !u.player);
        if (ok && k == R_SWAP) {
            for (int i = 0; i < n; i++)
                if (kind[i] == R_DEV && usb_slot_get(arg[i], &u)) usb_set_player(arg[i], !u.player);
            snprintf(s_msg, sizeof s_msg, " Players swapped");
        }
        if ((ok || (down & BIT(USB_PAD_RIGHT))) && k == R_SETUP) start_pick();
        if ((lr || ok) && k == R_TURBO) turbo_set((turbo_get() + ((down & BIT(USB_PAD_LEFT)) ? 3 : 1)) & 3);
        if ((ok && k == R_BACK) || (down & BIT(USB_PAD_B))) s_open = false;
        return redraw;
    }

    if (s_st == ST_PICK) {
        if (s_need_base) {
            for (int i = 0; i < 4; i++)
                if (usb_slot_get(i, &u) && u.can_setup) read_rep(i, s_base[i]);
            s_need_base = false;
            s_t0 = now;
            return false;
        }
        for (int i = 0; i < 4; i++) {
            if (!usb_slot_get(i, &u) || !u.can_setup) continue;
            read_rep(i, cur);
            if (usb_learn(i, s_base[i], cur, false, NULL) <= 0) continue;
            snprintf(s_name, sizeof s_name, "%s", u.name);
            s_slot = i;
            s_dev = u.dev;
            if (!usb_read_map(i, s_cur)) {
                to_list(" Cannot read pad layout");
                return true;
            }
            s_tsel = T_ALL;
            to_table(NULL); /* (the press that chose the pad is ignored: quiet) */
            return true;
        }
        if (down & BIT(USB_PAD_B)) to_list(" Cancelled"), redraw = true;
        else if (now - s_t0 > PICK_US) to_list(" No button seen"), redraw = true;
        return redraw;
    }

    if (!usb_slot_get(s_slot, &u) || u.dev != s_dev) {
        to_list(" Controller unplugged");
        return true;
    }

    if (s_st == ST_TABLE) {
        if (down & BIT(USB_PAD_UP)) s_tsel = (s_tsel + t_n() - 1) % t_n(), redraw = true;
        if (down & BIT(USB_PAD_DOWN)) s_tsel = (s_tsel + 1) % t_n(), redraw = true;
        if (reset_hold(s_tsel == T_AUTO && !inherits() ? s_slot : -1, held, pressed, right_edge, now, &redraw))
            return redraw;
        if (redraw || (down & (ok_bits | BIT(USB_PAD_B)))) s_msg[0] = 0, redraw = true;
        if (down & BIT(USB_PAD_B)) {
            to_list(NULL);
            return true;
        }
        if (down & ok_bits) {
            if (s_tsel == t_back()) to_list(NULL);
            else if (s_in_game && s_tsel == T_LAY) {
                bool own = !inherits();
                usb_save_t r = own ? usb_core_layout_drop(s_slot) : usb_core_layout_new(s_slot);
                usb_read_map(s_slot, s_cur);
                if (own) to_table(said(r, " Back to the default layout", " Could not delete this core's layout"));
                else to_table(said(r, " This core has its own layout now", " Could not save a layout for this core"));
            } else if (inherits()) to_table(" Choose a layout for this core only first");
            else if (s_tsel == T_ALL) start_learn(true, 0);
            else if (s_tsel == T_AUTO) reset_layout();
            else start_learn(false, s_tsel - 1);
        }
        return redraw;
    }

    /* learning: REL (wait until everything is let go), WAIT (a press), HOLD */
    if (down & BIT(USB_PAD_B)) { /* from another device: this one drives nothing */
        usb_slot_map_write(s_slot, s_cur);
        to_table(s_all ? " Stopped: no change" : " Cancelled");
        return true;
    }
    read_rep(s_slot, cur);
    bool rest = usb_learn(s_slot, s_base[s_slot], cur, true, NULL) == 0;
    if (s_st == ST_REL) {
        if (!rest) return false;
        released();
        return true;
    }
    if (s_st == ST_WAIT) {
        if (usb_learn(s_slot, s_base[s_slot], cur, false, e) <= 0) return false;
        memcpy(s_e, e, 4);
        s_t0 = now;
        s_st = ST_HOLD;
        return true;
    }
    /* ST_HOLD */
    if (rest) {
        step_done(false);
        released();
        return true;
    }
    if (now - s_t0 >= HOLD_US) {
        step_done(true);
        s_st = ST_REL;
        return true;
    }
    static int64_t last;
    if (now - last > 200000) { /* the hold bar */
        last = now;
        return true;
    }
    return false;
}

void pads_render(pads_put_fn put, int cols, int rows, int top)
{
    char t[128], d[32];
    for (int r = top; r < rows; r++) put(r, 0, "", PA_BODY, cols);
    bool wide = cols >= 48;
    if (s_st == ST_LIST) {
        put(top, 0, " Controllers", PA_HEAD, cols);
        int kind[MAX_ROWS], arg[MAX_ROWS], n = rows_build(kind, arg);
        int avail = rows - 2 - (top + 1), first = s_sel >= avail ? s_sel - avail + 1 : 0;
        int nw = cols - 13;
        usb_slot_t u;
        for (int i = first; i < n && i - first < avail; i++) {
            int a = i == s_sel ? PA_SEL : PA_BODY;
            switch (kind[i]) {
            case R_DEV:
                usb_slot_get(arg[i], &u);
                snprintf(t, sizeof t, "  %-*.*s%c < P%d >", nw, nw, u.name, u.custom ? '*' : ' ', u.player + 1);
                break;
            case R_ISSUE: {
                const usb_issue_t *e = &s_iss[arg[i]];
                char nm[40];
                if (e->name[0]) snprintf(nm, sizeof nm, "%s", e->name);
                else if (e->vid || e->pid) snprintf(nm, sizeof nm, "USB device %04X:%04X", e->vid, e->pid);
                else snprintf(nm, sizeof nm, "USB device on hub port %d", e->port);
                const char *what = e->kind == USB_KIND_MOUSE ? " mouse" : e->kind == USB_KIND_KEYBOARD ? " keyboard" : "";
                snprintf(t, sizeof t, "  %-*.*s%s: not in use", nw - (int)strlen(what) - 1, nw - (int)strlen(what) - 1, nm, what);
                break;
            }
            case R_SWAP: snprintf(t, sizeof t, "  Swap players"); break;
            case R_SETUP: snprintf(t, sizeof t, "  Set up a pad  (A or Right)"); break;
            case R_RESET:
                usb_slot_get(arg[i], &u);
                if (i == s_sel && s_reset_start >= 0)
                    snprintf(t, sizeof t, "  Keep holding Right... %d", s_seconds);
                else snprintf(t, sizeof t, "  Reset P%d: hold Right 3s", u.player + 1);
                break;
            case R_TURBO: snprintf(t, sizeof t, "  %-*s< %s>", cols - 12, "Turbo X/Y", turbo_name(turbo_get())); break;
            default: snprintf(t, sizeof t, "  Back"); break;
            }
            put(top + 1 + i - first, 0, t, a, cols);
        }
        bool issues = false;
        for (int i = 0; i < n; i++) issues |= kind[i] == R_ISSUE;
        if (s_msg[0]) put(rows - 2, 0, s_msg, PA_MSG, cols);
        else if (s_sel < n && kind[s_sel] == R_RESET) {
            usb_slot_get(arg[s_sel], &u);
            snprintf(t, sizeof t, " %.31s", u.name);
            put(rows - 2, 0, t, PA_MSG, cols);
            put(rows - 1, 0, " Keeps directions and A/B only", PA_HELP, cols);
            return;
        }
        else if (issues) put(rows - 2, 0, " Some USB devices are not in use: details on the web page", PA_MSG, cols);
        else put(rows - 2, 0, " Left/Right: player  * = set up", PA_HELP, cols);
        put(rows - 1, 0, " A choose   B back", PA_HELP, cols);
        return;
    }
    if (s_st == ST_PICK) {
        put(top, 0, " Set up a pad", PA_HEAD, cols);
        put(top + 2, 0, " Press any button on the pad", PA_BODY, cols);
        put(top + 3, 0, " to set up.", PA_BODY, cols);
        put(rows - 1, 0, " B on another pad: cancel", PA_HELP, cols);
        return;
    }
    usb_slot_t lu;
    char cn[24] = "";
    bool own = s_in_game && usb_slot_get(s_slot, &lu) && lu.layout == PADLAYOUT_CORE;
    if (s_in_game) state_core_name(usb_slot_get(s_slot, &lu) ? lu.core : -1, cn, sizeof cn);
    if (!s_in_game) snprintf(t, sizeof t, " Set up: %s", s_name);
    else snprintf(t, sizeof t, " Set up: %s (%s)", s_name, own ? cn : "default layout");
    put(top, 0, t, PA_HEAD, cols);
    if (s_st == ST_TABLE) {
        int avail = rows - 2 - (top + 1), first = s_tsel >= avail ? s_tsel - avail + 1 : 0;
        for (int i = first; i < t_n() && i - first < avail; i++) {
            int a = i == s_tsel ? PA_SEL : PA_BODY;
            if (i == T_ALL) snprintf(t, sizeof t, "  Learn all, one by one");
            else if (i == T_AUTO) {
                if (s_reset_start >= 0) snprintf(t, sizeof t, "  Keep holding Right... %d", s_seconds);
                else snprintf(t, sizeof t, "%s", s_in_game ? "  Automatic layout (reset)" : "  Reset to basics (D-pad + A/B)");
            }
            else if (i == t_back()) snprintf(t, sizeof t, "  Back");
            else if (s_in_game && i == T_LAY)
                snprintf(t, sizeof t, own ? "  Back to the default layout" : "  Use a layout for %s only", cn);
            else {
                int k = i - 1;
                usb_describe(s_slot, s_cur + s_ask[k].bit * 4, d, sizeof d);
                if (wide) snprintf(t, sizeof t, "  %-12s%-22s NES: %s", s_ask[k].name, d, s_ask[k].nes);
                else snprintf(t, sizeof t, "  %-11s%s", s_ask[k].name, d);
            }
            put(top + 1 + i - first, 0, t, a, cols);
        }
        if (s_msg[0]) put(rows - 2, 0, s_msg, PA_MSG, cols);
        else if (s_in_game && !own) put(rows - 2, 0, " The default layout: edit it from the main menu", PA_HELP, cols);
        else if (s_tsel == T_AUTO) put(rows - 2, 0, " A or hold Right 3s to reset", PA_HELP, cols);
        else put(rows - 2, 0, " A: press its new button", PA_HELP, cols);
        put(rows - 1, 0, " B back", PA_HELP, cols);
        return;
    }
    /* learning */
    snprintf(t, sizeof t, "   Press:  %s", s_ask[s_row < N_ASK ? s_row : N_ASK - 1].name);
    if (s_st == ST_REL) put(top + 2, 0, "   Let go...", PA_BODY, cols);
    else put(top + 2, 0, t, PA_SEL, cols);
    if (s_row < N_ASK) {
        snprintf(t, sizeof t, "   (NES: %s)", s_ask[s_row].nes);
        put(top + 3, 0, t, PA_BODY, cols);
    }
    if (s_msg[0]) put(top + 4, 0, s_msg, PA_MSG, cols);
    put(top + 5, 0, s_all ? " Hold any button 2 s: skip" : " Hold any button 2 s: none", PA_BODY, cols);
    if (s_st == ST_HOLD) {
        int64_t h = esp_timer_get_time() - s_t0;
        int fill = (int)(h * 20 / HOLD_US);
        if (fill > 20) fill = 20;
        snprintf(t, sizeof t, " [%.*s%*s]", fill, "####################", 20 - fill, "");
        put(top + 6, 0, t, PA_BODY, cols);
    }
    if (s_all) {
        snprintf(t, sizeof t, " %d of %d, %d set", s_row < N_ASK ? s_row + 1 : N_ASK, N_ASK, s_learned);
        put(top + 8, 0, t, PA_BODY, cols);
    }
    put(rows - 1, 0, s_all ? " B on another pad: stop" : " B on another pad: cancel", PA_HELP, cols);
}
