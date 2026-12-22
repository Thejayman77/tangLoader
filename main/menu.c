#include "startup.h"
#include "lease.h"
/* On-screen menu: the S3 side of the menu core (fabric/menu).
 *
 * A background task polls the running core through the shell. When it is the
 * menu core (core id 0x01), the task draws the screen into the core's cell
 * memory and reads S1/S2. Input also comes from the web (menu_key).
 *
 * Home (docs/LIBRARY.md): a column of systems on the left (one per system
 * named in the cores' metadata, launched by its main core; cores without a
 * system, such as test builds, are not listed), then Continue, Save states and
 * Settings; on the right the highlighted system's games from the library
 * (every game under N:/ROMS, main/library.h) by clean name, with the
 * selected game's box art and details at the far right. Settings holds
 * Controllers, Volume, Text size, the raw SD card browser, Refresh library
 * and Restart tangLoader.
 * Card browser (Settings): directories (select = open, ".." = up); a file opens in the stored
 * core whose file types (storage.h, core_meta_t) include its extension; when
 * more than one does, a short list asks which. A folder with INFO/INDEX.TXT (main/rominfo.h) shows the clean names,
 * sorted by them, with the box art and info of the selected ROM on the right.
 * Buttons: S1 = next (hold to repeat), S2 = open, hold S2 = back.
 * USB pad (fabric/usb, main/usb.c): up/down (held repeats), A/Start/Right
 * open, B/Left back; on the Volume line Left/Right change it (held repeats).
 */
#include "menu.h"
#include "jtag.h"

/* Display strings are cut to the screen on purpose. */
#pragma GCC diagnostic ignored "-Wformat-truncation"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "arcade.h"
#include "bg.h"
#include "gfx.h"
#include "cardfs.h"
#include "coreopt.h"
#include "gowin.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "ops.h"
#include "shell.h"
#include "linux_slot.h"
#include "linux_setup.h"
#include "tl_bridge.h"
#include "sysflow.h"
#include "sysrom.h"
#include "usb.h"
#include "volume.h"
#include "osd.h"
#include "state.h"
#include "save.h"
#include "picture.h"
#include "pads.h"
#include "turbo.h"
#include "rominfo.h"
#include "library.h"

#define MENU_CORE_ID 0x01
#define ROWS_MAX 56 /* the grid's rows (at most 37), then the text regions' rows */
/* Text regions (fabric/menu/tl_text.v; docs/THEMES.md "Text sizes"): up to
 * RG_N rectangles over the grid, each in its own size, their text in cell
 * rows RG_ROW0 and on (rows the grid never shows), drawn with put() there. */
#define RG_N 8
#define RG_ROW0 40
#define RG_REGS 0x200100u /* + 16k */
#define RG_DIRTY (1ULL << 63) /* in s_dirty: a region's settings changed */
enum { TS_8, TS_12, TS_16, TS_24 }; /* 8x16, 12x24, 16x32, 24x48 */
static const uint8_t ts_w[] = {8, 12, 16, 24}, ts_h[] = {16, 24, 32, 48};
typedef struct {
    uint16_t x0, x1, y0, y1;
    uint8_t size, row, on, pad; /* (no padding bytes: compared with memcmp) */
} rg_t;
static rg_t s_rg[RG_N], s_rg_sent[RG_N];
/* the home screen's regions and their cell rows */
enum { RG_TITLE, RG_LOGO, RG_COUNT, RG_DETAIL, RG_MSG, RG_HINT };
static const uint8_t rg_row[] = {40, 41, 44, 45, 49, 50};
#define LOGO_X 16   /* the logo area over the systems pane (docs/THEMES.md "Layout") */
#define LOGO_W 192
#define LOGO_H 140
#define TITLE_CX 616 /* the title: centered over columns 14-62, its middle at y 34 */
#define TITLE_CY 34
#define ROW_BYTES 256 /* 128 cells x {char, attr} */

/* attributes: {bg, fg}, indices into the text palette (s_tpal, written to
 * the menu core; docs/THEMES.md "Layout"). Background 0 shows the picture,
 * 8 the picture darkened (black when there is none). */
#define A_TITLE 0x1F   /* white on the bar blue */
#define A_PATH 0x0E    /* headings */
#define A_ITEM 0x07    /* text */
#define A_DIR 0x0B     /* blue: Continue / Save states / Settings, folders */
#define A_CORE 0x0A    /* the systems */
#define A_SEL 0x3F     /* white on the accent: the selection */
#define A_SELDIM 0x4F  /* white on the dark accent: the selection in the other column */
#define A_MSG 0x0C     /* messages */
#define A_HELP 0x17    /* text on the bar blue */
#define A_DIM 0x09     /* secondary text: counts, hints */
#define A_YEAR 0x06    /* year and publisher */
#define A_RULE 0x0D    /* the divider */
#define G_RULE "\x01" /* the divider glyph: a line along the cell's top edge (font8x16.hex) */
static const uint8_t s_tpal[16][3] = {
    {0, 0, 0},       /* 0 black: the picture shows */
    {42, 74, 138},   /* 1 bar blue */
    {0, 170, 0},     /* 2 */
    {176, 44, 52},   /* 3 accent */
    {96, 40, 48},    /* 4 accent, dark */
    {170, 0, 170},   /* 5 */
    {212, 170, 120}, /* 6 year / publisher */
    {232, 228, 220}, /* 7 text */
    {0, 0, 0},       /* 8 the picture darkened (black without one) */
    {138, 146, 156}, /* 9 secondary */
    {176, 190, 200}, /* A systems */
    {110, 200, 235}, /* B blue */
    {224, 96, 96},   /* C messages */
    {70, 110, 140},  /* D divider */
    {200, 206, 214}, /* E headings */
    {255, 255, 255}, /* F white */
};
#define TEXT_PAL 0x2000C0 /* menu_top.v */

enum { K_UP_DIR, K_DIR, K_FILE }; /* the card browser's entries */
typedef struct {
    char name[200];
    uint32_t size;
    uint8_t kind;
    int core;
    int16_t ri; /* K_FILE: its entry in s_ri, -1 none */
} item_t;

#define ITEMS_MAX 2000
static item_t *s_items;
static int s_n, s_sel, s_top;
static char s_path[260]; /* the card browser's folder ("0:/...") */
enum { M_HOME, M_CARD };
static int s_mode = M_HOME; /* the home screen, or the raw card browser (Settings) */
#define HOME_ART_X 736 /* the box art on the home screen: centered in columns 46-62 (2x) */
#define HOME_ART_W 272
static bool home_art(char *dir, size_t dn, char *rom, size_t rn, int *key);
static void home_render(void);
static void home_key(int k);
static char s_msg[120];
static int s_bg_shown; /* background on screen (bg_service, below) */
static int s_ent_shown;  /* the entry whose logo and title are on screen (bg_service) */
static char s_ent_name[40]; /* whose they are: until it is the selected entry, neither
                             * the pictures nor their text (no text replaced by a picture) */
static char s_ent_failed[40]; /* the entry whose pictures could not be looked for (card
                               * not usable): its text meanwhile (retried every 5 s) */
static bool s_logo_on, s_title_on; /* shown as pictures: home_render leaves out their text */
static char s_bg_preview[96]; /* console 'bg preview': this picture, no text, until a key */
// Automatic reload history belongs to the current explicit launch.
static int64_t reload_times[3];
static unsigned reload_count;
static bool reload_requested(uint8_t core)
{
    // The ops lock covers this probe and the generation reads.
    static bool missing;
    static uint32_t last_load;
    static uint8_t last_core;
    uint32_t load = ops_generation();
    if (missing && last_load == load && last_core == core) return false;
    missing = false;
    uint32_t faults = ops_fault_generation();
    int value = shell_creg_r8(0xB0B);
    if (value < 0 && faults == ops_fault_generation()) {
        last_load = load;
        last_core = core;
        missing = true;
    }
    return value == 1;
}

static bool allow_reload(int64_t now)
{
    if (reload_count == 3) {
        if (now - reload_times[0] < 60000000LL) return false;
        reload_times[0] = reload_times[1];
        reload_times[1] = reload_times[2];
        reload_count--;
    }
    reload_times[reload_count++] = now;
    return true;
}

static char s_last_rom[260];      /* last launched file (in-game menu: Reset game) */
static int s_last_core = -1;

#define SCREEN_BYTES (ROWS_MAX * ROW_BYTES)
/* CPU-only screen copies: leave internal RAM available for WiFi/DMA. */
static uint8_t (*s_scr)[ROW_BYTES];
static uint8_t (*s_sent)[ROW_BYTES]; /* what the core shows: a row that differs is sent */
static uint64_t s_dirty;
static const uint8_t saver_minutes[] = {0, 1, 5, 15};
static uint8_t s_saver_delay = 2;
static bool s_saver, s_wake_release;
static int64_t s_activity;
static int s_saver_step;
static int s_saver_bg = -1;
static bool s_fine;           /* 1x text (128x37) instead of 2x (64x18) */
static bool s_enabled = true;
static bool s_active;         /* menu core seen on the last poll */
static QueueHandle_t s_keys;
static SemaphoreHandle_t s_mx; /* screen + model */

/* ROM info of the folder shown (INFO/INDEX.TXT) and its box art in the core */
#define RI_MAX 2000
static rom_info_t *s_ri; /* RI_MAX, PSRAM */
static int s_nri;
static bool s_split;      /* the folder has ROM info: list left, art + info right */
static uint32_t s_list_gen; /* every new list (folder opened, root built) */
static struct {
    int shown;            /* item whose art is in the core, -1 none */
    uint32_t list;        /* s_list_gen it belongs to */
    bool on;
    int64_t last_key;
    char note[40];
    char last[160];       /* the last load's result (web /api/menu) */
} s_art = {.shown = -1};
#define ART_PANEL_X 512
#define ART_PANEL_W 512
static int art_y(void) { return s_fine ? 36 : 76; } /* the top of list row 2 */
/* the home layout (docs/THEMES.md "Layout") in 2x rows and columns; with
 * small text each is two (rows from 1: the grids start at y 12 and y 4) */
static int hr(int r) { return s_fine ? 2 * r + 1 : r; }  /* a 2x row's first row */
static int hre(int r) { return s_fine ? 2 * r + 2 : r; } /* and its last */
static int hc(int c) { return s_fine ? 2 * c : c; }
static int hce(int c) { return s_fine ? 2 * c + 1 : c; }
static int home_art_y(void) { return s_fine ? 4 + 16 * hr(3) : 12 + 32 * 3; } /* level with the game list */
static const char *disp(const item_t *it) { return s_split && it->ri >= 0 ? s_ri[it->ri].name : it->name; }

static void flush_now(void);
static uint16_t s_pads_keys; /* web/S1/S2 keys for the Controllers screen, as pad bits */
static bool s_on_level;      /* the Volume line is selected (pad Left/Right repeat) */
/* save-state browser (br_*, docs/STATES.md "Save-state browser"): platform,
 * then title, then that game's saves as a strip with its picture large */
#define BR_PLAT 16
static struct {
    bool open;
    int level;             /* 0 platforms, 1 titles, 2 saves */
    state_game_t *g;       /* a copy of the index (state.c) */
    int ng, cg;
    int plat[BR_PLAT], np, psel;
    int *gl, ngl, cgl;     /* the platform's games (indices into g), sorted */
    int gsel, gtop;
    int slot;              /* level 2: the selected slot (0 Auto, 1-4) */
    int page;              /* the slot whose picture is in the core, -1 none */
    bool pic_ok;
    bool recent;           /* titles: most recently saved first (NVS "brsort") */
    char note[80];
} s_br = {.page = -1};
static void br_render(void);
static void br_key(int k);
static void br_open(void);
/* "Open with": a file more than one stored core claims (ch_*); from the
 * save-state browser it carries the slot to load */
#define CH_MAX 8
static struct {
    bool open;
    char path[260];
    int ids[CH_MAX], n, sel;
    int slot; /* -1: a plain launch */
    bool br;  /* opened from the save-state browser: Back goes there */
} s_ch;
static void ch_open(const char *path, const int *ids, int n, int slot);
static void ch_render(void);
static void ch_key(int k);
/* A library game has existing states: choose before replacing the menu core. */
static struct {
    bool open;
    int core, slot; /* -1 = Play fresh; 0 = Auto */
    char path[300], title[96];
    state_slot_t slots[STATE_SLOTS];
} s_pick;
static void pick_render(void);
static bool chooser_open(void) { return s_ch.open || s_pick.open; }

/* A file the core could not run (fl_*): the reason, Game options (the
 * core's per-game options for this ROM, from its kept descriptor), Retry,
 * Back. docs/CORE_PROTOCOL.md "Core options", per-game. */
static struct {
    bool open;
    int id, hw, slot;   /* stored core, its shell core id, the state to load (-1 none) */
    char rom[260], why[120];
    int level, sel;     /* 0 the actions, 1 Game options */
    coreopt_t o[COREOPT_MAX];
    int n, gi[COREOPT_MAX], ng; /* the descriptor's options; the per-game ones' indices */
    bool loaded;        /* the ROM's file read (on opening Game options) */
    char note[80];
} s_fl;
static void fl_open(int id, const char *rom, int slot, const char *why);
static void fl_render(void);
static void fl_key(int k);
static int cols(void) { return s_fine ? 128 : 64; }
static int rows(void) { return s_fine ? 37 : 18; }

/* ------------------------------------------------------------------ screen */
static void put(int r, int c, const char *s, uint8_t attr, int width)
{
    if (r < 0 || r >= ROWS_MAX || (r >= rows() && r < RG_ROW0)) return;
    int cmax = r >= RG_ROW0 ? 128 : cols();
    for (int i = 0; i < width && c + i < cmax; i++) {
        unsigned char ch = *s ? (unsigned char)*s++ : ' ';
        if (ch >= 0x80) {
            while ((unsigned char)*s >= 0x80 && ((unsigned char)*s & 0xC0) == 0x80) s++; /* UTF-8 tail */
            ch = '?';
        }
        s_scr[r][(c + i) * 2] = ch;
        s_scr[r][(c + i) * 2 + 1] = attr;
    }
}

/* The core's screen is not known (a fresh menu core, or about to be
 * replaced): every row is sent again, whatever is redrawn meanwhile. */
static void screen_resend(void)
{
    memset(s_sent, 0xFF, SCREEN_BYTES);
    memset(s_rg_sent, 0xFF, sizeof s_rg_sent);
    s_dirty = ~0ULL;
}

/* Region k: text size sz with its top left at pixel (x, y), w x h cells,
 * its text in rows rg_row[k] .. + h - 1 from column 0. */
static void region(int k, int sz, int x, int y, int w, int h)
{
    s_rg[k] = (rg_t){.x0 = x, .x1 = x + w * ts_w[sz], .y0 = y, .y1 = y + h * ts_h[sz], .size = sz, .row = rg_row[k], .on = 1};
}

/* region k with text t (one line), centered in the box (bx, by, bw, bh) in
 * the largest of the sizes 'from' down to 'to' it fits */
static void region_text(int k, const char *t, uint8_t attr, int bx, int by, int bw, int bh, int from, int to)
{
    int n = (int)strlen(t), sz = from;
    while (sz > to && n * ts_w[sz] > bw) sz--;
    if (n * ts_w[sz] > bw) n = bw / ts_w[sz];
    if (n < 1) return;
    region(k, sz, bx + (bw - n * ts_w[sz]) / 2, by + (bh - ts_h[sz]) / 2, n, 1);
    put(rg_row[k], 0, t, attr, n);
}

/* after a redraw: exactly the rows that differ from what the core shows */
static void dirty_rows(void)
{
    for (int r = 0; r < ROWS_MAX; r++)
        if ((r < rows() || r >= RG_ROW0) && memcmp(s_scr[r], s_sent[r], ROW_BYTES)) s_dirty |= 1ULL << r;
        else s_dirty &= ~(1ULL << r);
    if (memcmp(s_rg, s_rg_sent, sizeof s_rg)) s_dirty |= RG_DIRTY;
    else s_dirty &= ~RG_DIRTY;
}

static int list_top_row(void) { return 2; }
static int list_rows(void) { return rows() - 4; }

static void ip_str(char *b, size_t n)
{
    esp_netif_t *nf = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip;
    if (nf && esp_netif_get_ip_info(nf, &ip) == ESP_OK && ip.ip.addr)
        snprintf(b, n, IPSTR, IP2STR(&ip.ip));
    else
        snprintf(b, n, "no WiFi");
}

static void pads_put(int r, int c, const char *t, int a, int w)
{
    static const uint8_t attr[] = {A_ITEM, A_SEL, A_PATH, A_HELP, A_MSG};
    put(r, c, t, attr[a], w);
}

/* row 1's right end: the USB state, shortened to what is left after 'used' cells */
static void usb_put(int used)
{
    const usb_info_t *u = usb_info();
    char t[140];
    snprintf(t, sizeof t, "USB: %s ", u->state == USB_ST_READY ? u->what
                                     : u->state == USB_ST_FAILED ? "device not usable"
                                     : u->state == USB_ST_ENUM ? "connecting..." : "no device");
    int room = cols() - used - 2;
    if ((int)strlen(t) > room && u->state == USB_ST_READY) {
        int nd = 1;
        for (const char *c = u->what; *c; c++) nd += *c == ',';
        snprintf(t, sizeof t, "USB: %d device%s ", nd, nd == 1 ? "" : "s");
    }
    if ((int)strlen(t) > room) return;
    put(1, cols() - (int)strlen(t), t, A_PATH, (int)strlen(t));
}

/* No USB gamepad or keyboard has a poll slot for NOCTL_US: a highlighted banner
 * over the bottom rows says so, with the web address. The menu stays visible and
 * usable underneath (S1/S2 and the web page still drive it). The delay covers USB
 * set-up after a core change; the banner goes as soon as a pad or keyboard is set up. */
#define NOCTL_US 8000000
static bool s_noctl;
static int64_t s_noctl_t;
static void noctl_banner(void)
{
    int w = cols(), r = rows() - 3;
    char t[140], ip[32];
    ip_str(ip, sizeof ip);
    /* the home screen's message, hint and details are regions the core draws over
     * the text rows (12x24 at y 428-584): off, or the hint covers the banner's last line */
    s_rg[RG_MSG].on = s_rg[RG_HINT].on = s_rg[RG_DETAIL].on = 0;
    /* every line fits the 64-column text mode */
    put(r, 0, " No USB gamepad or keyboard detected.", A_SEL, w);
    if (strcmp(ip, "no WiFi")) {
        put(r + 1, 0, " Connect one, or see why at http://tangloader.local/", A_SEL, w);
        snprintf(t, sizeof t, " or http://%s/ - this clears when one is set up", ip);
    } else {
        put(r + 1, 0, " Connect one. WiFi is not set up: see the install guide.", A_SEL, w);
        snprintf(t, sizeof t, " This clears by itself when one is set up.");
    }
    put(r + 2, 0, t, A_SEL, w);
}

static void render_screen(void);
/* Draw the screen; every row that differs from what the core shows is
 * sent, also rows nothing was drawn on (a shorter list after a longer one). */
static void render(void)
{
    if (s_saver || s_bg_preview[0]) { /* nothing over the picture */
        memset(s_scr, 0, SCREEN_BYTES);
        memset(s_rg, 0, sizeof s_rg);
        if (s_saver)
            put(1 + s_saver_step % (rows()-2), 1 + (s_saver_step * 7) % (cols()-12), "tangLoader", A_DIM, 10);
        dirty_rows();
        return;
    }
    render_screen();
    if (s_noctl) noctl_banner(); /* over every screen, the menu still visible above it */
    /* screens over the home screen and the card browser: the background
     * picture (if one is on) darkened behind all of them (home_render keeps
     * its art column clear) */
    if (s_mode != M_HOME || pads_is_open() || s_br.open || chooser_open() || s_fl.open)
        for (int r = 1; r < rows(); r++)
            for (int c = 0; c < cols(); c++)
                if (!(s_scr[r][c * 2 + 1] & 0xF0)) s_scr[r][c * 2 + 1] |= 0x80;
    dirty_rows();
}

static void render_screen(void)
{
    memset(s_scr, 0, SCREEN_BYTES);
    memset(s_rg, 0, sizeof s_rg); /* no regions unless the screen sets them */
    if (s_mode == M_HOME && !pads_is_open() && !s_br.open && !chooser_open() && !s_fl.open) {
        home_render(); /* its own header (the IP address and USB state are in Settings) */
        return;
    }
    int w = cols();
    char t[140], ip[32];
    ip_str(ip, sizeof ip);
    put(0, 0, " tangLoader", A_TITLE, w);
    snprintf(t, sizeof t, "%s ", ip);
    put(0, w - (int)strlen(t), t, A_TITLE, (int)strlen(t));
    if (s_mode == M_CARD) {
        snprintf(t, sizeof t, " %s", s_path);
        put(1, 0, t, A_PATH, w);
    }
    usb_put(s_mode == M_CARD ? (int)strlen(s_path) + 1 : 0);
    if (pads_is_open()) {
        pads_render(pads_put, w, rows(), 2);
        return;
    }
    if (s_br.open) {
        br_render();
        return;
    }
    if (s_pick.open) {
        pick_render();
        return;
    }
    if (s_ch.open) {
        ch_render();
        return;
    }
    if (s_fl.open) {
        fl_render();
        return;
    }

    int lr = list_rows();
    if (s_sel < s_top) s_top = s_sel;
    if (s_sel >= s_top + lr) s_top = s_sel - lr + 1;
    if (s_split) { /* names on the left, the selected ROM's art and info on the right */
        int lw = w / 2;
        for (int i = 0; i < lr; i++) {
            int k = s_top + i, r = list_top_row() + i;
            put(r, 0, "", A_ITEM, w);
            if (k >= s_n) continue;
            item_t *it = &s_items[k];
            uint8_t a = k == s_sel ? A_SEL : it->kind == K_DIR || it->kind == K_UP_DIR ? A_DIR : A_ITEM;
            snprintf(t, sizeof t, " %s%s", disp(it), it->kind == K_DIR ? "/" : "");
            put(r, 0, t, a, lw - 1);
        }
        if (s_n) {
            item_t *it = &s_items[s_sel];
            int cw = s_fine ? 8 : 16, ch = s_fine ? 16 : 32, y0 = s_fine ? 4 : 12;
            int c0 = lw + 1, tw = w - lw - 2, line = 0;
            int r0 = (art_y() + ART_MAX_H - y0 + ch - 1) / ch, rmax = rows() - 2;
            (void)cw;
#define INFO(attr, ...) do { if (r0 + line < rmax) { snprintf(t, sizeof t, __VA_ARGS__); put(r0 + line, c0, t, attr, tw); } line++; } while (0)
            if (it->kind == K_FILE && it->ri >= 0) {
                const rom_info_t *e = &s_ri[it->ri];
                if (s_fine) {
                    int nl = (int)strlen(e->name);
                    for (int o = 0; o < nl && o < 2 * tw; o += tw) INFO(A_PATH, "%.*s", tw, e->name + o);
                    line++;
                }
                if (s_fine) {
                    if (e->year[0]) INFO(A_ITEM, "%s", e->year);
                    if (e->publisher[0]) INFO(A_ITEM, "%s", e->publisher);
                    if (e->developer[0] && strcmp(e->developer, e->publisher)) INFO(A_ITEM, "Developer: %s", e->developer);
                } else if (e->year[0] || e->publisher[0])
                    INFO(A_ITEM, "%s%s%s", e->year, e->year[0] && e->publisher[0] ? "  " : "", e->publisher);
                if (e->genre[0]) INFO(A_ITEM, "%s", e->genre);
                if (e->players > 1) INFO(A_ITEM, "1-%d players", e->players);
                else if (e->players == 1) INFO(A_ITEM, "1 player");
                if (s_fine) line++;
                INFO(A_DIR, "%s", it->name);
                if (!e->art) {
                    int ra = (art_y() + ART_MAX_H / 2 - y0) / ch;
                    put(ra, c0 + (tw - 12) / 2, "(no box art)", A_ITEM, 12);
                }
            } else if (it->kind == K_FILE) {
                INFO(A_DIR, "%s", it->name);
                INFO(A_ITEM, "no info yet (web page)");
            }
#undef INFO
        }
        put(rows() - 2, 0, s_msg[0] ? s_msg : s_art.note, A_MSG, w);
        put(rows() - 1, 0, " S1 next   S2 open   hold S2 back", A_HELP, w);
        s_on_level = false;
        return;
    }
    for (int i = 0; i < lr; i++) {
        int k = s_top + i, r = list_top_row() + i;
        if (k >= s_n) {
            put(r, 0, "", A_ITEM, w);
            continue;
        }
        item_t *it = &s_items[k];
        uint8_t a = it->kind == K_DIR || it->kind == K_UP_DIR ? A_DIR : A_ITEM;
        if (k == s_sel) a = A_SEL;
        char right[24] = "";
        if (it->kind == K_FILE) {
            if (it->size >= 10 * 1024 * 1024) snprintf(right, sizeof right, "%lu MB ", (unsigned long)(it->size >> 20));
            else if (it->size >= 10 * 1024) snprintf(right, sizeof right, "%lu KB ", (unsigned long)(it->size >> 10));
            else snprintf(right, sizeof right, "%lu ", (unsigned long)it->size);
        } else if (it->kind == K_DIR)
            snprintf(right, sizeof right, "<DIR> ");
        int rw = (int)strlen(right);
        snprintf(t, sizeof t, " %s%s", it->name, it->kind == K_DIR ? "/" : "");
        put(r, 0, t, a, w - rw);
        put(r, w - rw, right, a, rw);
    }
    s_on_level = false;
    put(rows() - 2, 0, s_msg, A_MSG, w);
    put(rows() - 1, 0, " Up/Down pick   A open   B back (at the top: Settings)", A_HELP, w);
}

/* ------------------------------------------------------------------ cores by name */
/* The stored core whose name contains 'needle' (case-insensitive), lowest id
 * first: "menu" is the menu core that games return to. (Files open by the
 * cores' file types: storage_cores_for.) */
static bool has_word(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (!strncasecmp(hay, needle, n)) return true;
    return false;
}
static int find_core(const char *needle)
{
    core_header_t h;
    for (int id = 0; id <= CORE_ID_MAX; id++)
        if (storage_header(id, &h) && has_word(h.name, needle)) return id;
    return -1;
}

/* A stored core's name for titles: "tangLoader NES" -> "NES". */
static void core_title(int id, char *out, size_t n)
{
    core_header_t h;
    if (id < 0 || !storage_header(id, &h)) {
        snprintf(out, n, "Game");
        return;
    }
    const char *s = h.name;
    if (!strncasecmp(s, "tangLoader ", 11) && s[11]) s += 11;
    snprintf(out, n, "%s", s);
}

/* The stored core the FPGA runs now, by its usercode (inside a session).
 * Asked every time, not cached: the web can load another core, and a
 * reorder moves cores to other slots. The last launched core wins when it
 * has the same usercode (two stored copies of one build). -1 unknown. */
static uint32_t s_uc_want;
static int s_uc_id;
static void uc_cb(int id, const core_header_t *h, void *ctx)
{
    if (s_uc_id < 0 && h->usercode == s_uc_want) s_uc_id = id;
}
static int running_core(void)
{
    s_uc_want = gw_usercode();
    shell_reset_state(); /* the shell's instruction register was replaced */
    s_uc_id = -1;
    if (!s_uc_want) return -1;
    core_header_t h;
    if (s_last_core >= 0 && storage_header(s_last_core, &h) && h.usercode == s_uc_want) return s_last_core;
    storage_list(uc_cb, NULL);
    return s_uc_id;
}

static void no_core_msg(char *out, size_t n, const char *file)
{
    const char *ext = strrchr(file, '.');
    if (ext && ext[1]) snprintf(out, n, " no stored core opens %s files (file types: web page, Cores)", ext);
    else snprintf(out, n, " %s: no file type (no extension)", file);
}

/* ------------------------------------------------------------------ model */
static void home_show(int focus_left_kind);

static void ls_cb(const char *name, uint32_t size, bool dir, void *ctx)
{
    if (s_n >= ITEMS_MAX) return;
    if (name[0] == '.' || strcmp(name, "System Volume Information") == 0) return; /* macOS/Windows clutter */
    if (dir && ctx) { /* a folder of some core's system ROMs: never shown as games */
        const char *path = ctx;
        char full[300];
        snprintf(full, sizeof full, "%s%s%s", path, path[0] && path[strlen(path) - 1] == '/' ? "" : "/", name);
        if (sysrom_hidden_dir(full)) return;
    }
    item_t *it = &s_items[s_n++];
    snprintf(it->name, sizeof it->name, "%s", name);
    it->size = size;
    it->kind = dir ? K_DIR : K_FILE;
    it->ri = -1;
}

static int item_cmp(const void *a, const void *b)
{
    const item_t *x = a, *y = b;
    if (x->kind != y->kind) return x->kind - y->kind; /* K_UP_DIR, then dirs, then files */
    return strcasecmp(disp(x), disp(y));
}

static bool open_dir_raw(const char *path, char *msg, size_t n);

/* Open path; on failure keep showing the previous location. */
static bool open_dir(const char *path)
{
    char msg[160], prev[260];
    snprintf(prev, sizeof prev, "%s", s_path);
    int sel = s_sel, top = s_top;
    if (open_dir_raw(path, msg, sizeof msg)) {
        s_msg[0] = 0;
        return true;
    }
    if (!prev[0] || !open_dir_raw(prev, NULL, 0)) {
        home_show(-1); /* back to Settings, where the browser was opened */
        snprintf(s_msg, sizeof s_msg, " %s", msg);
        return false;
    }
    s_sel = sel < s_n ? sel : 0;
    s_top = top;
    snprintf(s_msg, sizeof s_msg, " %s", msg);
    return false;
}

static bool open_dir_raw(const char *path, char *msg, size_t n)
{
    char tmp[160];
    if (!msg) msg = tmp, n = sizeof tmp;
    s_n = 0;
    item_t *up = &s_items[s_n++];
    snprintf(up->name, sizeof up->name, "..");
    up->kind = K_UP_DIR;
    up->ri = -1;
    s_split = false;
    s_list_gen++;
    if (!card_ls(path, ls_cb, (void *)path, msg, n)) return false;
    /* ROM info: clean names, the INFO folder itself hidden */
    char m2[160];
    s_nri = s_ri ? rominfo_load(path, s_ri, RI_MAX, m2, sizeof m2) : -1;
    if (s_nri >= 0) {
        printf("menu: %s\n", m2);
        int o = 1;
        for (int i = 1; i < s_n; i++) {
            item_t *it = &s_items[i];
            if (it->kind == K_DIR && !strcasecmp(it->name, "INFO")) continue;
            if (it->kind == K_FILE)
                for (int k = 0; k < s_nri; k++)
                    if (!strcasecmp(s_ri[k].file, it->name)) {
                        it->ri = (int16_t)k;
                        s_split = s_split || s_ri[k].name[0];
                        if (!s_ri[k].name[0]) snprintf(s_ri[k].name, sizeof s_ri[k].name, "%s", it->name);
                        break;
                    }
            if (o != i) s_items[o] = *it;
            o++;
        }
        s_n = o;
    }
    qsort(s_items + 1, s_n - 1, sizeof(item_t), item_cmp);
    snprintf(s_path, sizeof s_path, "%s", path);
    s_sel = s_top = 0;
    return true;
}

static void go_up(void)
{
    char p[260];
    snprintf(p, sizeof p, "%s", s_path);
    char *sl = strrchr(p, '/');
    if (!sl || sl == p + 2) { /* "0:/" or "0:/X" -> parent */
        if (strlen(p) <= 3) {
            home_show(-1);
            s_msg[0] = 0;
            return;
        }
        p[3] = 0;
    } else
        *sl = 0;
    open_dir(p);
}

/* ------------------------------------------------------------------ save-state browser */
#define BR_PIC_X 384 /* the picture (256 x 240) centered, under the path line */
#define BR_PIC_Y 76

/* the preview off (own session; state_preview_to_core shows it) */
static void br_regs(bool on)
{
    (void)on;
    char msg[120];
    if (!ops_session_begin(msg, sizeof msg)) return;
    shell_reset_state();
    if (shell_present(NULL)) gfx_slot_off(GFX_PREV);
    ops_session_end();
}

static const state_game_t *br_game(void) { return s_br.ngl ? &s_br.g[s_br.gl[s_br.gsel]] : NULL; }

static int br_cmp_name(const void *a, const void *b)
{
    const state_game_t *x = &s_br.g[*(const int *)a], *y = &s_br.g[*(const int *)b];
    int c = strcasecmp(x->title, y->title);
    return c ? c : strcasecmp(x->dir, y->dir);
}
static int br_cmp_recent(const void *a, const void *b)
{
    const state_game_t *x = &s_br.g[*(const int *)a], *y = &s_br.g[*(const int *)b];
    return x->newest < y->newest ? 1 : x->newest > y->newest ? -1 : br_cmp_name(a, b);
}

/* the platform's games, sorted; the same game stays selected */
static void br_titles(void)
{
    const state_game_t *keep = s_br.ngl && s_br.level >= 1 ? br_game() : NULL;
    int core = s_br.np ? s_br.plat[s_br.psel] : -1;
    s_br.ngl = 0;
    for (int i = 0; i < s_br.ng; i++) {
        if (s_br.g[i].core != core) continue;
        if (s_br.ngl == s_br.cgl) {
            int nc = s_br.cgl ? s_br.cgl * 2 : 64;
            int *gl = heap_caps_realloc(s_br.gl, nc * sizeof *gl, MALLOC_CAP_SPIRAM);
            if (!gl) break;
            s_br.gl = gl, s_br.cgl = nc;
        }
        s_br.gl[s_br.ngl++] = i;
    }
    qsort(s_br.gl, s_br.ngl, sizeof *s_br.gl, s_br.recent ? br_cmp_recent : br_cmp_name);
    s_br.gsel = 0;
    for (int i = 0; keep && i < s_br.ngl; i++)
        if (&s_br.g[s_br.gl[i]] == keep) s_br.gsel = i;
}

static void br_render(void)
{
    int w = cols(), rows_n = rows() - 4;
    char t[200], pn[48] = "";
    if (s_br.np) state_core_name(s_br.plat[s_br.psel], pn, sizeof pn);
    const state_game_t *g = br_game();
    if (s_br.level == 0) snprintf(t, sizeof t, " Save states");
    else if (s_br.level == 1) snprintf(t, sizeof t, " Save states > %s", pn);
    else snprintf(t, sizeof t, " Save states > %s > %s", pn, g ? g->title : "");
    put(1, 0, t, A_PATH, w);
    if (s_br.level == 0) {
        if (!s_br.np) {
            put(3, 2, "No save states on the card yet.", A_ITEM, w - 2);
            put(5, 2, "Save one from a game's in-game menu (Home).", A_ITEM, w - 2);
        }
        for (int i = 0; i < s_br.np && i < rows_n; i++) {
            int games = 0;
            for (int k = 0; k < s_br.ng; k++) games += s_br.g[k].core == s_br.plat[i];
            char nm[48];
            state_core_name(s_br.plat[i], nm, sizeof nm);
            snprintf(t, sizeof t, " %-30s %3d game%s", nm, games, games == 1 ? "" : "s");
            put(2 + i, 0, t, i == s_br.psel ? A_SEL : A_ITEM, w);
        }
        put(rows() - 1, 0, s_br.note[0] ? s_br.note : " Up/Down pick   A open   B back", s_br.note[0] ? A_MSG : A_HELP, w);
        return;
    }
    if (s_br.level == 1) {
        if (s_br.gsel < s_br.gtop) s_br.gtop = s_br.gsel;
        if (s_br.gsel >= s_br.gtop + rows_n) s_br.gtop = s_br.gsel - rows_n + 1;
        for (int r = 0; r < rows_n && s_br.gtop + r < s_br.ngl; r++) {
            int k = s_br.gtop + r;
            const state_game_t *x = &s_br.g[s_br.gl[k]];
            bool dup = false; /* two ROM files with one title: the file name tells them apart */
            for (int i = 0; i < s_br.ngl && !dup; i++)
                dup = i != k && !strcasecmp(s_br.g[s_br.gl[i]].title, x->title);
            if (dup) snprintf(t, sizeof t, " %s  (%s)", x->title, x->rom[0] ? x->rom : x->stem);
            else snprintf(t, sizeof t, " %s", x->title);
            put(2 + r, 0, t, k == s_br.gsel ? A_SEL : A_ITEM, w);
        }
        put(rows() - 1, 0, s_br.note[0] ? s_br.note : s_br.recent ? " Up/Down pick   A open   <> sort: recent first   B back" : " Up/Down pick   A open   <> sort: A-Z   B back",
            s_br.note[0] ? A_MSG : A_HELP, w);
        return;
    }
    /* level 2: the strip under the picture */
    int r0 = (BR_PIC_Y + 240 - (s_fine ? 4 : 12)) / (s_fine ? 16 : 32) + 1;
    char strip[120] = " ";
    for (int sl = 0; sl < STATE_SLOTS; sl++) {
        char one[16];
        snprintf(one, sizeof one, sl == STATE_AUTO ? "Auto" : "%d", sl);
        size_t o = strlen(strip);
        snprintf(strip + o, sizeof strip - o, sl == s_br.slot ? "[%s] " : " %s  ", one);
    }
    put(r0, 0, strip, A_ITEM, w);
    char age[32] = "";
    if (g && g->used & 1 << s_br.slot) state_age(g->t[s_br.slot], age, sizeof age);
    char nm[8];
    if (s_br.slot == STATE_AUTO) snprintf(nm, sizeof nm, "Auto");
    else snprintf(nm, sizeof nm, "Slot %d", s_br.slot);
    snprintf(t, sizeof t, " %s  %s", nm, g && g->used & 1 << s_br.slot ? (age[0] ? age : "saved") : "empty");
    put(r0 + 1, 0, t, A_DIR, w);
    put(rows() - 1, 0, s_br.note[0] ? s_br.note : " <> slot   A play from here   B back", s_br.note[0] ? A_MSG : A_HELP, w);
}

/* level 2: the selected slot's picture into the core (s_mx held; released
 * meanwhile); an empty slot or no picture: off (black) */
static void br_load_page(void)
{
    if (s_br.level != 2 || s_br.page == s_br.slot) return;
    const state_game_t *g = br_game();
    s_br.page = -1;
    s_br.pic_ok = false;
    br_regs(false);
    if (!g || !(g->used & 1 << s_br.slot)) {
        s_br.page = s_br.slot;
        return;
    }
    static state_entry_t e;
    snprintf(e.file, sizeof e.file, "%s/STATES/%s.S%c", g->dir, g->stem, s_br.slot == STATE_AUTO ? 'A' : '0' + s_br.slot);
    e.rom[0] = 0, e.slot = s_br.slot, e.time = g->t[s_br.slot], e.core = g->core;
    bool ok = false;
    char msg[120];
    xSemaphoreGive(s_mx);
    state_preview_to_core(&e, BR_PIC_X, BR_PIC_Y, &ok, msg, sizeof msg);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    printf("menu: preview: %s: %s\n", e.file, msg);
    s_br.page = s_br.slot;
    s_br.pic_ok = ok;
}

static void br_close(void)
{
    s_br.open = false;
    s_br.page = -1;
    br_regs(false);
    home_show(-2); /* Save states highlighted */
}

static void br_open(void)
{
    snprintf(s_msg, sizeof s_msg, " looking for save states ...");
    render();
    flush_now();
    char msg[120];
    xSemaphoreGive(s_mx);
    int n = state_index_copy(&s_br.g, &s_br.cg, false, msg, sizeof msg);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (n < 0) {
        snprintf(s_msg, sizeof s_msg, " %s", msg);
        render();
        return;
    }
    nvs_handle_t h;
    uint8_t rec = 0;
    if (nvs_open("tl", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "brsort", &rec);
        nvs_close(h);
    }
    s_br.recent = rec;
    const state_game_t *g = s_br.g;
    s_br.ng = n;
    /* the platforms: the cores that made the saves, in the order of the stored cores */
    int keep = s_br.np ? s_br.plat[s_br.psel] : -1;
    s_br.np = 0;
    for (int i = 0; i < n; i++) {
        int c = g[i].core, k = 0;
        while (k < s_br.np && s_br.plat[k] != c) k++;
        if (k == s_br.np && s_br.np < BR_PLAT) s_br.plat[s_br.np++] = c;
    }
    s_br.psel = 0;
    for (int i = 0; i < s_br.np; i++)
        if (s_br.plat[i] == keep) s_br.psel = i;
    s_msg[0] = 0;
    s_br.open = true;
    s_br.level = 0;
    s_br.page = -1;
    s_br.note[0] = 0;
    render();
    screen_resend();
}

static bool launch(int id, const char *p, int slot);

/* ------------------------------------------------------------------ open with */
static void ch_render(void)
{
    int w = cols();
    char t[160];
    const char *nm = strrchr(s_ch.path, '/');
    nm = nm ? nm + 1 : s_ch.path;
    if (s_ch.slot >= 0) snprintf(t, sizeof t, s_ch.slot ? " Play %s from slot %d with:" : " Play %s from Auto with:", nm, s_ch.slot);
    else snprintf(t, sizeof t, " Open %s with:", nm);
    put(2, 0, t, A_PATH, w);
    for (int i = 0; i < s_ch.n; i++) {
        core_header_t h;
        if (!storage_header(s_ch.ids[i], &h)) snprintf(h.name, sizeof h.name, "?");
        core_meta_t m;
        storage_meta_get(s_ch.ids[i], &m);
        bool main = storage_is_main(s_ch.ids[i]);
        snprintf(t, sizeof t, " Core %d: %s%s%s", s_ch.ids[i], h.name, main ? "   (home screen's " : "", main ? m.sys : "");
        if (main) snprintf(t + strlen(t), sizeof t - strlen(t), ")");
        put(4 + i, 0, t, i == s_ch.sel ? A_SEL : A_CORE, w);
    }
    put(rows() - 2, 0, s_msg, A_MSG, w);
    put(rows() - 1, 0, " S1 next   S2 open   hold S2 back", A_HELP, w);
}

static void ch_key(int k)
{
    switch (k) {
    case MENU_KEY_UP: s_ch.sel = (s_ch.sel + s_ch.n - 1) % s_ch.n; break;
    case MENU_KEY_DOWN:
    case MENU_KEY_NEXT: s_ch.sel = (s_ch.sel + 1) % s_ch.n; break;
    case MENU_KEY_LEFT:
    case MENU_KEY_BACK:
        s_ch.open = false;
        if (s_ch.br) { /* back to the browser it came from */
            render();
            br_open();
            return;
        }
        break;
    case MENU_KEY_RIGHT:
    case MENU_KEY_SELECT: {
        s_ch.open = false;
        char p[260];
        snprintf(p, sizeof p, "%s", s_ch.path);
        launch(s_ch.ids[s_ch.sel], p, s_ch.slot);
        break;
    }
    }
    render();
}

static void ch_open(const char *path, const int *ids, int n, int slot)
{
    s_ch.open = true;
    snprintf(s_ch.path, sizeof s_ch.path, "%s", path);
    memcpy(s_ch.ids, ids, n * sizeof ids[0]);
    s_ch.n = n;
    s_ch.slot = slot;
    s_ch.br = slot >= 0;
    s_ch.sel = 0;
    for (int i = 0; i < n; i++)
        if (ids[i] == s_last_core) s_ch.sel = i;
    s_msg[0] = 0;
}

/* ------------------------------------------------------------------ failed launch */
static int fl_actions(int *a) /* 0 Game options, 1 Retry, 2 Back */
{
    int n = 0;
    if (s_fl.ng && s_fl.hw >= 0 && s_fl.rom[0]) a[n++] = 0; /* per-game options need a game */
    a[n++] = 1, a[n++] = 2;
    return n;
}

static void fl_render(void)
{
    int w = cols();
    char t[200];
    const char *nm = strrchr(s_fl.rom, '/');
    nm = nm ? nm + 1 : s_fl.rom;
    core_header_t h;
    if (!storage_header(s_fl.id, &h)) snprintf(h.name, sizeof h.name, "core %d", s_fl.id);
    if (nm[0]) snprintf(t, sizeof t, " %s could not start %s", h.name, nm);
    else snprintf(t, sizeof t, " %s could not start", h.name);
    put(2, 0, t, A_PATH, w);
    snprintf(t, sizeof t, " %s", s_fl.why);
    put(3, 0, t, A_MSG, w);
    if (s_fl.level == 0) {
        static const char *lbl[3] = {" Game options", " Retry", " Back"};
        int a[3], n = fl_actions(a);
        for (int i = 0; i < n; i++) put(5 + i, 0, lbl[a[i]], i == s_fl.sel ? A_SEL : A_ITEM, w);
        put(rows() - 2, 0, s_fl.note, A_MSG, w);
        put(rows() - 1, 0, " Up/Down pick   A choose   B back", A_HELP, w);
        return;
    }
    put(5, 0, " Game options (this game only, used from its next start):", A_DIR, w);
    for (int i = 0; i < s_fl.ng; i++) {
        const coreopt_t *o = &s_fl.o[s_fl.gi[i]];
        snprintf(t, sizeof t, "   %-17s <  %-7s >", o->label, o->val[o->cur]);
        put(7 + i, 0, t, i == s_fl.sel ? A_SEL : A_ITEM, w);
    }
    put(rows() - 3, 0, " Change these only if the game was detected wrongly.", A_HELP, w);
    put(rows() - 2, 0, s_fl.note, A_MSG, w);
    put(rows() - 1, 0, " Up/Down pick   <> change   B back", A_HELP, w);
}

static void fl_key(int k)
{
    s_fl.note[0] = 0;
    if (s_fl.level == 1) {
        if (k == MENU_KEY_UP && s_fl.sel > 0) s_fl.sel--;
        else if ((k == MENU_KEY_DOWN || k == MENU_KEY_NEXT) && s_fl.ng) s_fl.sel = (s_fl.sel + 1) % s_fl.ng;
        else if (k == MENU_KEY_BACK) s_fl.level = 0, s_fl.sel = 0;
        else if ((k == MENU_KEY_LEFT || k == MENU_KEY_RIGHT || k == MENU_KEY_SELECT) && s_fl.ng) {
            coreopt_t *o = &s_fl.o[s_fl.gi[s_fl.sel]];
            int was = o->cur;
            o->cur = (o->cur + (k == MENU_KEY_LEFT ? o->nval - 1 : 1)) % o->nval;
            static char text[512];
            char msg[120];
            coreopt_game_text(s_fl.o, s_fl.n, text, sizeof text);
            xSemaphoreGive(s_mx);
            bool ok = card_gameopt_write(s_fl.rom, s_fl.hw, text, msg, sizeof msg);
            xSemaphoreTake(s_mx, portMAX_DELAY);
            if (!ok) {
                o->cur = was;
                snprintf(s_fl.note, sizeof s_fl.note, " Not saved: %.70s", msg);
            }
        }
        render();
        return;
    }
    int a[3], n = fl_actions(a);
    if (k == MENU_KEY_UP) s_fl.sel = (s_fl.sel + n - 1) % n;
    else if (k == MENU_KEY_DOWN || k == MENU_KEY_NEXT) s_fl.sel = (s_fl.sel + 1) % n;
    else if (k == MENU_KEY_BACK || k == MENU_KEY_LEFT || ((k == MENU_KEY_SELECT || k == MENU_KEY_RIGHT) && a[s_fl.sel] == 2)) {
        s_fl.open = false;
        s_msg[0] = 0;
    } else if (k == MENU_KEY_SELECT || k == MENU_KEY_RIGHT) {
        if (a[s_fl.sel] == 1) { /* Retry */
            s_fl.open = false;
            static char p[260];
            snprintf(p, sizeof p, "%s", s_fl.rom);
            launch(s_fl.id, p, s_fl.slot);
        } else { /* Game options: this ROM's values, read now */
            if (!s_fl.loaded) {
                static char text[512];
                char msg[120];
                xSemaphoreGive(s_mx);
                bool ok = card_gameopt_read(s_fl.rom, s_fl.hw, text, sizeof text, msg, sizeof msg);
                xSemaphoreTake(s_mx, portMAX_DELAY);
                if (!ok) {
                    snprintf(s_fl.note, sizeof s_fl.note, " %.76s", msg);
                    render();
                    return;
                }
                coreopt_game_apply(s_fl.o, s_fl.n, text);
                s_fl.loaded = true;
            }
            s_fl.level = 1, s_fl.sel = 0;
        }
    }
    render();
}

/* after a launch the core refused: the screen, with the core's kept
 * descriptor's per-game options when it has some */
static void fl_open(int id, const char *rom, int slot, const char *why)
{
    memset(&s_fl, 0, sizeof s_fl);
    s_fl.open = true;
    s_fl.id = id, s_fl.slot = slot;
    s_fl.hw = card_launch_core_id();
    snprintf(s_fl.rom, sizeof s_fl.rom, "%s", rom);
    snprintf(s_fl.why, sizeof s_fl.why, "%s", why);
    uint8_t d[STORAGE_DESC_LEN];
    if (storage_desc_get(id, d)) s_fl.n = coreopt_parse(d, sizeof d, s_fl.o, COREOPT_MAX, NULL);
    if (s_fl.n < 0) s_fl.n = 0;
    for (int i = 0; i < s_fl.n; i++)
        if (s_fl.o[i].game) s_fl.gi[s_fl.ng++] = i;
}

/* ------------------------------------------------------------------ box art */
static bool s_art_hide_pending;

static void art_off(void) /* own session */
{
    char msg[120];
    s_art.on = false;
    s_art.shown = -1;
    ops_result_t result = ops_session_try(OPS_ART, 0, msg, sizeof msg);
    s_art_hide_pending = result == OPS_BUSY;
    if (result != OPS_OK) return;
    shell_reset_state();
    if (shell_present(NULL)) rominfo_art_off();
    ops_session_end();
}

/* The box art the screen wants now: its folder and file, a key for "the
 * same picture" (with s_list_gen) and the panel. False: none. */
static bool art_target(char *dir, size_t dn, char *rom, size_t rn, int *key, int *px, int *pw)
{
    if (s_mode == M_HOME) {
        *px = HOME_ART_X, *pw = HOME_ART_W;
        return home_art(dir, dn, rom, rn, key);
    }
    if (!s_split || !s_n) return false;
    const item_t *it = &s_items[s_sel];
    if (it->kind != K_FILE || it->ri < 0 || !s_ri[it->ri].art) return false;
    snprintf(dir, dn, "%s", s_path);
    snprintf(rom, rn, "%s", it->name);
    *key = s_sel, *px = ART_PANEL_X, *pw = ART_PANEL_W;
    return true;
}

/* after a key: the art shown no longer matches the selection */
static void art_check(void)
{
    char d[260], r[200];
    int key = -1, px, pw;
    if (!art_target(d, sizeof d, r, sizeof r, &key, &px, &pw)) key = -1;
    s_art.last_key = esp_timer_get_time();
    if (s_art.on && (s_art.shown != key || s_art.list != s_list_gen)) art_off();
    if (s_art.shown != key) s_art.note[0] = 0;
}

static bool scrolling(void);

/* the selection's art, once the keys have rested (s_mx held; released meanwhile) */
static void art_service(void)
{
    if (s_art_hide_pending) return; /* finish the previous hide before loading its replacement */
    if (!s_active || s_br.open || chooser_open() || s_fl.open || pads_is_open() || scrolling()) return;
    char dir[260], rom[200], msg[160];
    int sel, px, pw, w, h;
    if (!art_target(dir, sizeof dir, rom, sizeof rom, &sel, &px, &pw)) return;
    if (s_art.shown == sel && s_art.list == s_list_gen) return;
    if (uxQueueMessagesWaiting(s_keys) || esp_timer_get_time() - s_art.last_key < 150000) return;
    if (!ops_menu_reserve(OPS_ART)) return;
    uint32_t list = s_list_gen;
    if (s_dirty) flush_now();
    xSemaphoreGive(s_mx);
    bool ok = rominfo_art_to_core(dir, rom, px, s_mode == M_HOME ? home_art_y() : art_y(), pw, &w, &h, msg, sizeof msg);
    ops_menu_release();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    printf("menu: art: %s\n", msg);
    snprintf(s_art.last, sizeof s_art.last, "%s", msg);
    s_art.shown = sel; /* also when it failed: no retry loop */
    s_art.list = list;
    s_art.on = ok;
    if (!ok) snprintf(s_art.note, sizeof s_art.note, " box art not readable");
    char d2[260], r2[200];
    int now = -1;
    if (!art_target(d2, sizeof d2, r2, sizeof r2, &now, &px, &pw)) now = -1;
    if (ok && (now != sel || s_list_gen != list)) art_off(); /* moved on meanwhile */
    render();
}

/* the web page wrote ROM info: reload the folder shown, same file selected */
static void info_service(void)
{
    static uint32_t seen;
    uint32_t g = rominfo_gen();
    if (g == seen) return;
    if (!s_active || s_mode != M_CARD || s_br.open || chooser_open() || pads_is_open() || uxQueueMessagesWaiting(s_keys)) return;
    if (!ops_menu_reserve(OPS_INFO)) return;
    seen = g;
    char was[sizeof s_items[0].name] = "", path[260];
    if (s_n) snprintf(was, sizeof was, "%s", s_items[s_sel].name);
    snprintf(path, sizeof path, "%s", s_path);
    int top = s_top;
    if (s_art.on) art_off();
    s_art.shown = -1;
    bool opened = open_dir(path);
    ops_menu_release();
    if (!opened) return;
    for (int i = 0; i < s_n; i++)
        if (!strcmp(s_items[i].name, was)) s_sel = i;
    s_top = top <= s_sel ? top : s_sel;
    render();
}

/* Of the stored cores that open a file (ids), the one to start it in: the
 * only one; else of those known to be hardware core hw (the save's maker;
 * -1 any), the only one or its system's main core. -1: ask (the chooser). */
static int pick_core(const int *ids, int nc, int hw)
{
    if (nc == 1) return ids[0];
    int made = -1, nm = 0, main = -1, nmain = 0;
    for (int i = 0; i < nc; i++)
        if (hw >= 0 && storage_hwid(ids[i]) == hw) made = ids[i], nm++;
    if (nm == 1) return made;
    for (int i = 0; i < nc; i++)
        if ((!nm || storage_hwid(ids[i]) == hw) && storage_is_main(ids[i])) main = ids[i], nmain++;
    return nmain == 1 ? main : -1;
}

static void br_key(int k)
{
    s_br.note[0] = 0;
    if (s_br.level == 0) {
        if (k == MENU_KEY_UP && s_br.psel > 0) s_br.psel--;
        else if ((k == MENU_KEY_DOWN || k == MENU_KEY_NEXT) && s_br.np) s_br.psel = (s_br.psel + 1) % s_br.np;
        else if (k == MENU_KEY_BACK || k == MENU_KEY_LEFT) {
            br_close();
            render();
            return;
        } else if ((k == MENU_KEY_SELECT || k == MENU_KEY_RIGHT) && s_br.np) {
            s_br.ngl = 0;
            br_titles();
            s_br.level = 1;
            s_br.gtop = 0;
        }
        render();
        return;
    }
    if (s_br.level == 1) {
        if (k == MENU_KEY_UP && s_br.gsel > 0) s_br.gsel--;
        else if ((k == MENU_KEY_DOWN || k == MENU_KEY_NEXT) && s_br.ngl) s_br.gsel = (s_br.gsel + 1) % s_br.ngl;
        else if (k == MENU_KEY_LEFT || k == MENU_KEY_RIGHT) { /* the sort, remembered */
            s_br.recent = !s_br.recent;
            br_titles();
            nvs_handle_t h;
            if (nvs_open("tl", NVS_READWRITE, &h) == ESP_OK) {
                nvs_set_u8(h, "brsort", s_br.recent);
                nvs_commit(h);
                nvs_close(h);
            }
        } else if (k == MENU_KEY_BACK) s_br.level = 0;
        else if (k == MENU_KEY_SELECT && s_br.ngl) {
            const state_game_t *g = br_game();
            s_br.slot = STATE_AUTO; /* start on the newest save */
            for (int sl = 0; sl < STATE_SLOTS; sl++)
                if (g->used & 1 << sl && (!(g->used & 1 << s_br.slot) || g->t[sl] > g->t[s_br.slot])) s_br.slot = sl;
            s_br.level = 2;
            s_br.page = -1;
        }
        render();
        if (s_br.level == 2 && uxQueueMessagesWaiting(s_keys) == 0) br_load_page();
        return;
    }
    /* level 2: the strip */
    const state_game_t *g = br_game();
    if (k == MENU_KEY_LEFT) s_br.slot = (s_br.slot + STATE_SLOTS - 1) % STATE_SLOTS;
    else if (k == MENU_KEY_RIGHT || k == MENU_KEY_NEXT) s_br.slot = (s_br.slot + 1) % STATE_SLOTS;
    else if (k == MENU_KEY_BACK || k == MENU_KEY_UP) {
        s_br.level = 1;
        s_br.page = -1;
        br_regs(false);
    } else if (k == MENU_KEY_SELECT && g) {
        if (!(g->used & 1 << s_br.slot)) {
            snprintf(s_br.note, sizeof s_br.note, " That slot is empty");
            render();
            return;
        }
        char rom[300];
        snprintf(rom, sizeof rom, "%s/%s", g->dir, g->rom);
        if (!g->rom[0]) {
            snprintf(s_br.note, sizeof s_br.note, " this state file cannot be read");
            render();
            return;
        }
        int ids[CH_MAX], nc = storage_cores_for(rom, ids, CH_MAX);
        if (!nc) {
            no_core_msg(s_br.note, sizeof s_br.note, rom);
            render();
            return;
        }
        int slot = s_br.slot;
        s_br.open = false; /* the game core (or the chooser) replaces the browser and its picture */
        s_br.page = -1;
        br_regs(false);
        home_show(-3); /* stays where it was */
        /* the header names the hardware core that made it: the one stored
         * core known to be that core launches it; otherwise ask */
        int use = pick_core(ids, nc, g->core);
        if (use >= 0) launch(use, rom, slot);
        else ch_open(rom, ids, nc, slot);
        render();
        return;
    }
    render();
    if (s_br.level == 2 && uxQueueMessagesWaiting(s_keys) == 0) br_load_page(); /* skip slots moved past */
}

/* after a burst of keys: the picture that was skipped */
static void br_service(void)
{
    if (s_br.open && s_active && s_br.level == 2 && s_br.page != s_br.slot && uxQueueMessagesWaiting(s_keys) == 0) br_load_page();
}

/* the shell core id on the FPGA now (-1 unknown), and the menu core back:
 * for the system-ROM check (sysflow.h) */
static int running_core_id(void)
{
    char m[120];
    uint32_t st = 0;
    int id = -1;
    if (ops_session_begin(m, sizeof m)) {
        shell_reset_state();
        if (shell_present(NULL) && shell_cmd(SH_STATUS, 0, &st)) id = (int)((st >> 24) & 0xFF);
        ops_session_end();
    }
    return id;
}
static bool load_menu_core(void)
{
    int mid = find_core("menu");
    char m[120];
    return mid >= 0 && ops_load(mid, false, m, sizeof m);
}

/* Start a file in core 'id' (s_mx held; released while loading). With
 * slot >= 0 the save state is loaded straight away (the browser): no
 * "Continue?" prompt. A file the core does not take sends the menu core
 * back with the reason. */
static bool launch_target(int id,const char *p,int slot,const linux_approval *approved);
static bool launch(int id,const char *p,int slot)
{
    return launch_target(id,p,slot,NULL);
}
static bool launch_target(int id,const char *p,int slot,const linux_approval *approved)
{
    char msg[160];
    const char *name = strrchr(p, '/');
    name = name ? name + 1 : p;
    core_header_t ch;
    bool bare = !p[0] && storage_header(id, &ch);
    if (!p[0]) name = bare ? ch.name : "the core";
    /* Before replacing the loader, including web Play and the final setup
     * confirmation. Automatic checker/installer restarts stay in the core. */
    if ((approved || !strcasecmp(p, TL_NORMAL) || !strcasecmp(p, TL_INSTALL) ||
         !strcasecmp(p, TL_CHECK) || (bare && linux_slot(id, &ch))) &&
        !usb_has_full_speed_keyboard()) {
        snprintf(s_msg, sizeof s_msg, " " LINUX_KEYBOARD_MSG);
        return false;
    }
    snprintf(s_msg, sizeof s_msg, " starting %s ...", name);
    render();
    if (s_active) flush_now(); /* only into the menu core: a game core takes stream bytes as its ROM */
    xSemaphoreGive(s_mx);
    /* its system ROMs, from the kept descriptor, before the core is configured
     * (with the menu core put back for the failed-launch screen if a first
     * start had already replaced it) */
    static const sysflow_ops_t sops = {storage_sys_get, card_sysrom_check, running_core_id, load_menu_core};
    bool menu_back;
    if (!sysflow_precheck(&sops, id, p, msg, sizeof msg, &menu_back)) {
        printf("menu: %s: %s%s\n", name, msg, menu_back ? " (menu core put back)" : "");
        xSemaphoreTake(s_mx, portMAX_DELAY);
        snprintf(s_msg, sizeof s_msg, " %s: %s", name, msg);
        if (card_launch_reason()[0]) fl_open(id, p, slot, card_launch_reason());
        if (menu_back) s_active = false; /* a fresh menu core: the poll redraws it */
        return false;
    }
    /* an arcade set: its files found and checked before the core is
     * configured, from the core's kept set list (a core never read is
     * checked after, against its own list) */
    static uint8_t *kt; /* AS1_BYTES, PSRAM */
    if (!kt) kt = heap_caps_malloc(AS1_BYTES, MALLOC_CAP_SPIRAM);
    size_t pl = strlen(p);
    if (kt && pl > 4 && !strcasecmp(p + pl - 4, ".zip") && storage_sets_get(id, kt, NULL, 0) == STORAGE_SETS_OK &&
        !card_zip_preflight(kt, p, msg, sizeof msg)) {
        const char *why = card_launch_reason()[0] ? card_launch_reason() : msg;
        /* the failed-launch screen needs the menu core: a game running (a
         * web /api/play), or not knowing, puts it back (as sysflow_precheck) */
        bool back = running_core_id() != SYSFLOW_MENU_CORE_ID && load_menu_core();
        card_zip_forget();
        printf("menu: %s: %s (the core not loaded%s)\n", name, msg, back ? "; menu core put back" : "");
        xSemaphoreTake(s_mx, portMAX_DELAY);
        snprintf(s_msg, sizeof s_msg, " %s: %s", name, why);
        if (card_launch_reason()[0]) fl_open(id, p, slot, why);
        if (back) s_active = false; /* a fresh menu core: the poll redraws it */
        return false;
    }
    bool loaded = ops_load(id, false, msg, sizeof msg);
    bool ok = loaded && (approved ? card_setup_install(approved,msg,sizeof msg) : card_launch(p, 0x1, msg, sizeof msg)); /* core_status[0] = ROM loaded */
    const uint8_t *stx;
    const char *sre;
    int ss = card_launch_sets(&stx, &sre);
    if (loaded && ss != STORAGE_SETS_NONE) storage_sets_put(id, ss, sre, stx); /* the running core's list is the authority */
    if (!loaded) card_zip_forget();
    char why[120] = "";
    if (loaded && coreopt_desc()) storage_desc_put(id, coreopt_desc()); /* for when the core is not running */
    const uint8_t *kd;
    int hs = card_launch_sysdesc(&kd);
    if (loaded && hs >= 0) storage_sys_put(id, hs ? kd : NULL); /* the core's own list is the authority */
    if (ok && card_launch_core_id() == CORE_ID_NES && !(card_launch_status() & 0x10)) /* NES [4]: mapper in the core */
        snprintf(why, sizeof why, "mapper %d is not supported (licensed North American boards only)",
                 (int)(card_launch_info() & 0xFF));
    else if (loaded && !ok)
    {
        if (card_launch_reason()[0]) snprintf(why, sizeof why, "%s", card_launch_reason());
        else if (card_launch_status() & 2) snprintf(why, sizeof why, "%s", card_launch_core_msg()[0] ? card_launch_core_msg() : "the core cannot run this file");
        else if (card_launch_streamed()) snprintf(why, sizeof why, "the core did not take it (status 0x%04lX)",
                                                  (unsigned long)card_launch_status());
        else snprintf(why, sizeof why, "it could not be loaded (console: %.60s)", msg);
    }
    if (why[0]) { /* back to the menu core with the reason */
        int mid = find_core("menu");
        char m2[120];
        printf("menu: %s: %s (%s)\n", name, why, msg);
        if (mid >= 0) ops_load(mid, false, m2, sizeof m2);
        xSemaphoreTake(s_mx, portMAX_DELAY);
        snprintf(s_msg, sizeof s_msg, " %s: %s", name, why);
        if (loaded && ((card_launch_status() & 2) || card_launch_reason()[0]))
            fl_open(id, p, slot, why); /* the core refused the file, or a system ROM is wrong: options, retry */
        s_active = false;
        return false;
    }
    reload_count = 0;
    snprintf(s_last_rom, sizeof s_last_rom, "%s", approved ? TL_NORMAL : p);
    int hw = storage_hwid_from_launch(loaded, ok, card_launch_core_id());
    if (hw >= 0) storage_hwid_note(id, hw); /* this stored core is that hardware core (save-state files name it) */
    if (ok && slot >= 0) { /* pause, load, let go (as the web page does) */
        char m2[160];
        bool paused = false;
        if (ops_session_begin(m2, sizeof m2)) {
            shell_reset_state();
            paused = shell_present(NULL) && shell_cmd(SH_CORE_CTRL, 2, NULL);
            ops_session_end();
        }
        vTaskDelay(pdMS_TO_TICKS(50));
        bool lok = paused && state_load(p, slot, m2, sizeof m2);
        char m3[120];
        if (paused && ops_session_begin(m3, sizeof m3)) {
            shell_reset_state();
            shell_cmd(SH_CORE_CTRL, 0, NULL);
            ops_session_end();
        }
        printf("menu: browser: %s slot %d: %s\n", name, slot, lok ? "loaded" : m2);
        if (!lok) snprintf(msg, sizeof msg, "%s started, but the state did not load", name);
    }
    s_last_core = id;
    printf("menu: %s\n", msg);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    snprintf(s_msg, sizeof s_msg, " %s", msg);
    s_active = false;
    return ok;
}

/* ------------------------------------------------------------------ home */
/* docs/LIBRARY.md. Left: the systems (each one's main core), then
 * Continue, Save states, Settings; the systems scroll, the three stay. Right: the highlighted
 * entry's list; Right/A moves into it, Left/B comes back. Each system
 * keeps its own selection and scroll. */
enum { L_CORE, L_CONT, L_STATES, L_SET };
#define LEFT_MAX 40
static struct {
    uint8_t kind;
    int core;
    char name[40];
    bool linux_start, dos_start;
} s_left[LEFT_MAX];
static int s_nl, s_lsel, s_ltop;      /* s_ltop: the first system shown */
static bool s_focus_r;                /* the right list has the focus */
static int *s_view, s_nv;             /* the system's games: indices into s_lib.g */
static int s_view_core = -2;          /* the core s_view was made for (-2 none) */
static struct {
    linux_approval request;
    int id,step;
    int64_t expires,earliest;
    bool armed;
} setup_prompt;

/* The first complete screen write starts the guard. Require a later
 * neutral poll so input latched during a stalled redraw cannot confirm. */
static void setup_screen_poll(bool drawn, bool neutral)
{
    if (!setup_prompt.step || setup_prompt.armed || !drawn) return;
    int64_t now = esp_timer_get_time();
    if (!setup_prompt.earliest) setup_prompt.earliest = now + 500000;
    else if (neutral && now >= setup_prompt.earliest) setup_prompt.armed = true;
}

static bool s_view_setup;
static bool local_input; /* menu task, only true while dispatching hardware keys */
static bool s_view_start;             /* a "Start <system>" line on top (no files, system ROMs, or not yet asked) */
static int s_rsel, s_rtop;            /* right list, the Start line counted */
static struct { int16_t sel, top; } s_pos[CORE_ID_MAX + 1];
static library_t s_lib;
static bool s_lib_ok, s_lib_force;
static bool s_lib_tried;              /* built (or failed) for s_lib_key: a failure waits for Refresh or a change */
static uint32_t s_lib_key[4];
static char s_lib_note[100];
static bool s_restart;                /* Restart tangLoader: navigation starts over */
enum { S_CTRL, S_VOL, S_OUTPUT, S_TEXT, S_SAVER, S_CARD0, S_CARD1, S_REFRESH, S_RESTART, S_N };
static struct {
    bool known, have, force;
    char title[96], dir[200], rom[96], sys[40];
    int core; /* the hardware id that made it */
    int64_t t;
} s_cont;

/* Applications are not ROM indices. Row zero remains the normal boot. */
#include "catalog.h"
static bool have_dos_game;
static const app_list *app_menu=&default_apps;
#include "dos_menu.h"
#include "catalog.inc"
#include "dos_main.h"
atomic_flag dos_switch = ATOMIC_FLAG_INIT;
static uint32_t dos_displayed_crc;
static const app_list *shortcut_list(void)
{
    if (!s_nl || s_left[s_lsel].kind!=L_CORE) return NULL;
    if (s_left[s_lsel].dos_start && have_dos_game) return &dos_apps;
    return s_left[s_lsel].linux_start ? app_menu : NULL;
}
static const app_entry *shortcut_rows(void)
{
    return shortcut_list()==&dos_apps && games ? games->entries : shortcut_list()->entries;
}
static int shortcut_count(void)
{
    return shortcut_list()==&dos_apps && games ? games->count : shortcut_list()->count;
}
// This last row is generated locally, never read from APPS.TSV.
static bool reinstall_row(int row)
{
    return !s_view_setup && shortcut_list()==app_menu && row==app_menu->count;
}
static const app_entry *shortcut_row(int row)
{
    static const app_entry reinstall={"","Reinstall Linux","Erases Linux files","Partition 3 only"};
    return reinstall_row(row) ? &reinstall : &shortcut_rows()[row];
}
static bool setup_selected(bool reinstall)
{
    return reinstall ? reinstall_row(s_rsel) : s_view_setup && s_rsel==0;
}
static bool dos_direct;
static uint32_t dos_generation;
static bool app_text(void *ctx,const uint8_t *data,size_t len)
{
    if (len>=4096 || memchr(data,0,len)) return false;
    memcpy(ctx,data,len);
    ((char *)ctx)[len]=0;
    return true;
}
static app_list *read_apps(void)
{
    char msg[100];
    char *buf=heap_caps_calloc(1,4096,MALLOC_CAP_SPIRAM);
    app_list *list=heap_caps_malloc(sizeof *list,MALLOC_CAP_SPIRAM);
    if (!buf || !list ||
        !rominfo_file_read("0:/ROMS/INFO/APPS.TSV",app_text,buf,msg,sizeof msg) ||
        !parse_apps(buf,list)) {
        free(list);
        list=NULL;
    }
    free(buf);
    return list;
}
static void set_apps(app_list *next)
{
    if (app_menu!=&default_apps) free((void *)app_menu);
    app_menu=next?next:&default_apps;
}
static int right_n(void)
{
    if (!s_nl) return 0;
    int k = s_left[s_lsel].kind;
    if (k == L_CORE && shortcut_list()) return s_view_setup ? 1 : shortcut_count() + (shortcut_list()==app_menu);
    return k == L_CORE ? s_nv + s_view_start : k == L_SET ? S_N : 0;
}

static bool core_claims(void *ctx, const char *file) { return storage_meta_claims(ctx, file); }

/* ---- Arcade (tangCade docs/LOADING.md, "The library"): one system whose
 * games are the zips named by the kept set lists of its cores; each game
 * launches in the highest-ranked core naming it (arc_claim) ---- */
#define ARC_CORES_MAX 8
static struct {
    arc_core_t c[ARC_CORES_MAX];
    as1_list_t *lists[ARC_CORES_MAX];
    int n;
    uint32_t key[2];
    bool built;
} s_arc;

static bool is_arcade(const core_meta_t *m) { return !strcasecmp(m->sys, "Arcade"); }

static void arc_build(void)
{
    uint32_t key[2] = {storage_gen(), storage_sets_gen()};
    if (s_arc.built && !memcmp(key, s_arc.key, sizeof key)) return;
    memcpy(s_arc.key, key, sizeof key);
    s_arc.built = true;
    s_arc.n = 0;
    static uint8_t *text; /* AS1_BYTES, PSRAM */
    if (!text) text = heap_caps_malloc(AS1_BYTES, MALLOC_CAP_SPIRAM);
    if (!text) return;
    core_header_t h;
    core_meta_t m;
    for (int id = 0; id <= CORE_ID_MAX && s_arc.n < ARC_CORES_MAX; id++) {
        if (!storage_header(id, &h) || !storage_meta_get(id, &m) || !is_arcade(&m)) continue;
        if (storage_sets_get(id, text, NULL, 0) != STORAGE_SETS_OK) continue;
        int k = s_arc.n, bad;
        if (!s_arc.lists[k]) s_arc.lists[k] = heap_caps_malloc(sizeof *s_arc.lists[k], MALLOC_CAP_SPIRAM);
        if (!s_arc.lists[k] || as1_parse(text, AS1_BYTES, s_arc.lists[k], &bad) <= 0) continue;
        s_arc.c[k] = (arc_core_t){id, m.rank, s_arc.lists[k]};
        s_arc.n++;
    }
}

/* the core that runs an arcade zip, -1 none (*title its set's title) */
static int arc_core_for(const char *file, const char **title)
{
    arc_build();
    int set = -1, k = arc_claim(s_arc.c, s_arc.n, file, &set);
    if (k < 0) return -1;
    if (title) *title = s_arc.c[k].list->set[set].title;
    return s_arc.c[k].id;
}
static bool arc_claims(void *ctx, const char *file) { return arc_core_for(file, NULL) >= 0; }

/* an arcade game's title: its set's, unless INFO/INDEX.TXT named it (the
 * library's fallback title is the file name without its extension) */
static void arc_titles(void)
{
    for (int i = 0; i < s_nv; i++) {
        lib_game_t *g = &s_lib.g[s_view[i]];
        const char *t, *dot = strrchr(g->ri.file, '.');
        int bl = dot ? (int)(dot - g->ri.file) : (int)strlen(g->ri.file);
        if ((int)strlen(g->ri.name) == bl && !strncasecmp(g->ri.name, g->ri.file, bl) && arc_core_for(g->ri.file, &t) >= 0)
            snprintf(g->ri.name, sizeof g->ri.name, "%s", t);
    }
}

static void pos_save(void)
{
    if (s_view_core >= 0 && s_view_core <= CORE_ID_MAX) s_pos[s_view_core].sel = (int16_t)s_rsel, s_pos[s_view_core].top = (int16_t)s_rtop;
}

/* the highlighted left entry's right list (its kept position) */
static void view_make(void)
{
    pos_save();
    s_list_gen++;
    setup_prompt.step=0;
    s_view_setup=false;
    s_nv = 0, s_view_start = false, s_rsel = s_rtop = 0;
    s_view_core = -2;
    if (!s_nl) return;
    if (s_left[s_lsel].kind != L_CORE) {
        s_view_core = -1;
        return;
    }
    int id = s_left[s_lsel].core;
    if (shortcut_list()) {
        s_view_core = id;
        uint8_t pending_cid[16];
        s_view_setup=s_left[s_lsel].linux_start && ((setup_new() && !lease_dirty()) || setup_pending(pending_cid));
        s_view_start = true;
        return;
    }
    core_meta_t m;
    storage_meta_get(id, &m);
    static uint8_t sd[SYSROM_DESC_LEN];
    /* a core never started may have system ROMs (CoCo BASIC with no cartridge):
     * offered until it has said (any launch asks) */
    bool arc = is_arcade(&m);
    s_view_start = !arc && (!m.types[0] || storage_sys_get(id, sd) || !storage_sys_known(id));
    if (!s_view) s_view = heap_caps_malloc(LIB_GAMES_MAX * sizeof *s_view, MALLOC_CAP_SPIRAM);
    if (s_view && s_lib_ok && arc) {
        s_nv = lib_view(&s_lib, arc_claims, NULL, s_view, LIB_GAMES_MAX);
        arc_titles();
        s_nv = lib_view(&s_lib, arc_claims, NULL, s_view, LIB_GAMES_MAX); /* sorted by the set titles */
    } else if (s_view && s_lib_ok && m.types[0]) s_nv = lib_view(&s_lib, core_claims, &m, s_view, LIB_GAMES_MAX);
    s_view_core = id;
    int n = right_n();
    s_rsel = s_pos[id].sel < n ? s_pos[id].sel : 0;
    s_rtop = s_pos[id].top <= s_rsel ? s_pos[id].top : s_rsel;
}

/* the left column from the stored cores; the same entry stays highlighted */
static void left_cb(int id, const core_header_t *h, void *ctx)
{
    core_meta_t m;
    if (s_nl >= LEFT_MAX - 3) return;
    bool installed = linux_slot(id, h);
    if(installed)for(int i=0;i<s_nl;i++)if(s_left[i].linux_start)return;
    if (installed) snprintf(m.sys, sizeof m.sys, "Linux");
    else if (!storage_meta_get(id, &m) || !m.sys[0] || storage_system_core(m.sys) != id) return;
    s_left[s_nl].linux_start = installed;
    s_left[s_nl].dos_start = !installed && dos_candidate(id, m.sys, h);
    if (s_left[s_nl].dos_start) dos_displayed_crc = h->data_crc32;
    s_left[s_nl].kind = L_CORE, s_left[s_nl].core = id;
    snprintf(s_left[s_nl].name, sizeof s_left[s_nl].name, "%s", m.sys);
    s_nl++;
}
static void left_make(void)
{
    int kind = s_nl ? s_left[s_lsel].kind : L_CORE;
    char was[40]; /* a system stays highlighted by its name (its main core may change) */
    snprintf(was, sizeof was, "%s", s_nl ? s_left[s_lsel].name : "");
    s_nl = 0;
    storage_list(left_cb, NULL);
    static const char *fixed[] = {"Continue", "Save states", "Settings"};
    for (int i = 0; i < 3; i++) {
        s_left[s_nl].kind = (uint8_t)(L_CONT + i), s_left[s_nl].core = -1;
        snprintf(s_left[s_nl].name, sizeof s_left[s_nl].name, "%s", fixed[i]);
        s_nl++;
    }
    s_lsel = 0;
    for (int i = 0; i < s_nl; i++)
        if (s_left[i].kind == kind && (kind != L_CORE || !strcasecmp(s_left[i].name, was))) s_lsel = i;
    int keep = s_rsel, keept = s_rtop;
    bool same = s_left[s_lsel].kind == L_CORE ? s_view_core == s_left[s_lsel].core : s_view_core == -1;
    view_make();
    if (same) { /* the same list again (cores changed elsewhere): stay on the line */
        s_rsel = keep < right_n() ? keep : 0;
        s_rtop = keept <= s_rsel ? keept : s_rsel;
    } else if (!right_n()) s_focus_r = false;
}

/* home again: -1 Settings (card browser left), -2 Save states, -3 as it was */
static void home_show(int where)
{
    int part = s_path[0] == '1'; /* the card browser's partition: its Settings line */
    s_mode = M_HOME;
    s_path[0] = 0;
    s_split = false;
    s_list_gen++;
    if (where != -3) {
        int kind = where == -1 ? L_SET : L_STATES;
        for (int i = 0; i < s_nl; i++)
            if (s_left[i].kind == kind) s_lsel = i;
        s_focus_r = where == -1;
        view_make();
        if (where == -1) s_rsel = S_CARD0 + part;
    }
}

static const char *set_label(int i, char *t, size_t n)
{
    switch (i) {
    case S_CTRL: snprintf(t, n, "Controllers"); break;
    case S_VOL:
        volume_label(t, n);
        break;
    case S_OUTPUT: snprintf(t, n, "Audio output  < %s >", audio_route_name(audio_route_get())); break;
    case S_SAVER:
        if (s_saver_delay) snprintf(t, n, "Screensaver   < %u min >", saver_minutes[s_saver_delay]);
        else snprintf(t, n, "Screensaver   < Off >");
        break;
    case S_TEXT: snprintf(t, n, "Text size     < %s >", s_fine ? "small" : "large"); break;
    case S_CARD0: snprintf(t, n, "SD card browser, partition 1"); break;
    case S_CARD1: snprintf(t, n, "SD card browser, partition 2"); break;
    case S_REFRESH: snprintf(t, n, "Refresh library"); break;
    default: snprintf(t, n, "Restart tangLoader"); break;
    }
    return t;
}

static bool home_art(char *dir, size_t dn, char *rom, size_t rn, int *key)
{
    if (!s_focus_r || !s_nl || s_left[s_lsel].kind != L_CORE || !s_lib_ok) return false;
    if (!s_view_setup && !reinstall_row(s_rsel) && shortcut_list() && shortcut_list()!=&default_apps) {
        snprintf(dir,dn,"0:/ROMS");
        bool dos=shortcut_list()==&dos_apps;
        snprintf(rom,rn,"%c%s",dos?'D':'L',s_rsel?shortcut_row(s_rsel)->id:"shell");
        *key=LIB_GAMES_MAX+(dos?APP_MAX:0)+s_rsel;
        return true;
    }
    int k = s_rsel - s_view_start;
    if (k < 0 || k >= s_nv) return false;
    const lib_game_t *g = &s_lib.g[s_view[k]];
    if (!g->ri.art) return false;
    snprintf(dir, dn, "%s", s_lib.dirs[g->dir]);
    snprintf(rom, rn, "%s", g->ri.file);
    *key = s_view[k];
    return true;
}

/* the system's name for the title: its database name ("Nintendo - Nintendo
 * Entertainment System" -> "Nintendo Entertainment System", "Atari - 2600"
 * -> "Atari 2600"), else the name on the home screen */
static void sys_title(int id, const char *name, char *out, size_t n)
{
    core_meta_t m;
    const char *d = storage_meta_get(id, &m) && m.db[0] ? strstr(m.db, " - ") : NULL;
    if (!d) {
        snprintf(out, n, "%s", name);
        return;
    }
    int ml = (int)(d - m.db);
    if (!strncasecmp(d + 3, m.db, ml)) snprintf(out, n, "%s", d + 3);
    else snprintf(out, n, "%.*s %s", ml, m.db, d + 3);
}

/* darken the picture behind a pane (2x rows and columns; cells drawn over
 * the picture, background 0, become 8) */
static void home_pane(int r0, int r1, int c0, int c1)
{
    for (int r = hr(r0); r <= hre(r1) && r < rows(); r++)
        for (int c = hc(c0); c <= hce(c1) && c < cols(); c++)
            if (!(s_scr[r][c * 2 + 1] & 0xF0)) s_scr[r][c * 2 + 1] |= 0x80;
}

static void home_render(void)
{
    if (setup_prompt.step) {
        const bool review = setup_prompt.step == 1;
        const bool reinstall = setup_prompt.request.reinstall;
        const int width = 52, x = (cols() - width) / 2, y = (rows() - 9) / 2;
        home_pane(0, 17, 0, 63);
        for (int i = 0; i < 9; i++) put(y+i, x, "", A_HELP, width);
        put(y, x, review ? (reinstall ? "  Reinstall Linux                              1/2"
                                      : "  Linux setup                                  1/2")
                         : "  Confirm Linux installation                   2/2", A_SELDIM, width);
        put(y+2, x, "  SD card partition 3  (16 GiB)", A_TITLE, width);
        put(y+3, x, reinstall ? "  Erases ALL Linux files, including /root." : "  Installing Linux erases all data on it.", A_TITLE, width);
        put(y+5, x, review ? "  Press RIGHT to review before installing"
                           : "  Press A or Enter to erase and install Linux", A_SEL, width);
        put(y+7, x, "  B or Esc cancels", A_HELP, width);
        return;
    }
    char t[200];
    const int kind = s_nl ? s_left[s_lsel].kind : L_SET;
    const bool core = kind == L_CORE;
    /* the right side: the game list (columns 14-44) and the details under
     * the box art (46-62); other entries use both (14-62) */
    const int g0 = hc(14), gw = (core ? hce(44) : hce(62)) - g0 + 1, gr0 = hr(3), lr = hre(15) - gr0 + 1;
    /* header: the system's short name where the logo goes (a picture later),
     * the title centered over the right side, the game count over the list */
    /* the entry's pictures are known (loaded, or found missing): its logo and
     * title are those pictures, or else its name as text */
    const bool ent_known = s_nl && ((s_ent_shown >= 0 && !strcasecmp(s_ent_name, s_left[s_lsel].name)) ||
                                    !strcasecmp(s_ent_failed, s_left[s_lsel].name));
    if (core && ent_known && !s_logo_on) /* the name in the logo area, as large as it fits */
        region_text(RG_LOGO, s_left[s_lsel].name, A_PATH, LOGO_X, 0, LOGO_W, LOGO_H, TS_24, TS_12);
    if (core) sys_title(s_left[s_lsel].core, s_left[s_lsel].name, t, sizeof t);
    else snprintf(t, sizeof t, "%s", s_nl ? s_left[s_lsel].name : "");
    /* (in pixels: the right side starts at x 224 in both text sizes) */
    if (ent_known && !s_title_on) region_text(RG_TITLE, t, A_PATH, TITLE_CX - 392, TITLE_CY - 24, 784, 48, TS_24, TS_12);
    if (core && s_lib_ok && (s_nv || !s_view_start)) {
        snprintf(t, sizeof t, "%d game%s", s_nv, s_nv == 1 ? "" : "s");
        if (s_fine) put(hr(2), g0, t, A_DIM, (int)strlen(t));
        else { /* 12x24, at the list's left edge, low in its row */
            region(RG_COUNT, TS_12, 224, 80, (int)strlen(t), 1);
            put(rg_row[RG_COUNT], 0, t, A_DIM, (int)strlen(t));
        }
    }
    /* the systems pane (columns 1-12): the systems scroll in rows 4-10, a
     * divider along the top of row 11, the fixed entries centered below */
    const int s0 = hc(1), sw = hce(12) - s0 + 1;
    int ncore = 0;
    for (int i = 0; i < s_nl; i++) ncore += s_left[i].kind == L_CORE;
    int sa = hre(10) - hr(4) + 1;
    if (s_lsel < ncore) {
        if (s_lsel < s_ltop) s_ltop = s_lsel;
        if (s_lsel >= s_ltop + sa) s_ltop = s_lsel - sa + 1;
    }
    if (s_ltop > ncore - sa) s_ltop = ncore > sa ? ncore - sa : 0;
    int nfix = s_nl - ncore, fa = hr(11) + 1, fb = hre(15), f0 = fa + (fb - fa + 1 - nfix) / 2;
    for (int i = 0; i < s_nl; i++) {
        int r;
        if (i < ncore) {
            if (i < s_ltop || i >= s_ltop + sa) continue;
            r = hr(4) + i - s_ltop;
        } else r = f0 + (i - ncore);
        uint8_t a = i == s_lsel ? (s_focus_r ? A_SELDIM : A_SEL) : s_left[i].kind == L_CORE ? A_CORE : A_DIR;
        bool more = i < ncore && ((i == s_ltop && s_ltop > 0) || (i == s_ltop + sa - 1 && i < ncore - 1));
        snprintf(t, sizeof t, " %s", s_left[i].name);
        put(r, s0, t, a, sw);
        if (more) put(r, s0 + sw - 1, i == s_ltop && s_ltop > 0 ? "^" : "v", a, 1); /* more above / below */
    }
    if (!ncore) put(hr(4), s0, " (no systems)", A_ITEM, sw);
    for (int c = 0; c < sw; c++) put(hr(11), s0 + c, G_RULE, A_RULE, 1);
    /* the list */
    int n = right_n();
    if (s_rsel < s_rtop) s_rtop = s_rsel;
    if (s_rsel >= s_rtop + lr) s_rtop = s_rsel - lr + 1;
    for (int i = 0; i < lr && s_rtop + i < n; i++) {
        int k = s_rtop + i, r = gr0 + i;
        uint8_t a = k == s_rsel && s_focus_r ? A_SEL : A_ITEM;
        if (kind == L_SET) set_label(k, t + 1, sizeof t - 1), t[0] = ' ';
        else if (shortcut_list() && !s_view_setup) {
            snprintf(t, sizeof t, " %s", shortcut_row(k)->title);
            if (!k && a != A_SEL) a = A_CORE;
        }
        else if (s_view_start && k == 0) {
            snprintf(t, sizeof t, s_view_setup ?
                (setup_new() ? " Set up %s" : " Continue %s") : " Start %s",s_left[s_lsel].name);
            if (a != A_SEL) a = A_CORE;
        } else {
            int gi = s_view[k - s_view_start];
            if (lib_view_dup(&s_lib, s_view, s_nv, k - s_view_start))
                snprintf(t, sizeof t, " %s (%s)", s_lib.g[gi].ri.name, lib_dir_short(&s_lib, gi));
            else snprintf(t, sizeof t, " %s", s_lib.g[gi].ri.name);
        }
        put(r, g0, t, a, gw);
    }
    if (core && !n) {
        core_meta_t m;
        storage_meta_get(s_left[s_lsel].core, &m);
        if (!s_lib_ok) put(gr0, g0, s_lib_note[0] ? s_lib_note : " Reading the library ...", A_ITEM, gw);
        else {
            snprintf(t, sizeof t, " No games yet: put .%s files", m.types);
            for (char *c = t; *c; c++)
                if (*c == ',') *c = '/';
            put(gr0, g0, t, A_ITEM, gw);
            put(gr0 + 1, g0, " in a folder under ROMS on the card", A_ITEM, gw);
            put(gr0 + 2, g0, " (Settings: Refresh library).", A_ITEM, gw);
        }
    } else if (kind == L_CONT) {
        if (!s_cont.known) put(gr0, g0, " Looking for the last game ...", A_ITEM, gw);
        else if (!s_cont.have) {
            put(gr0, g0, " No resume point yet. Choose", A_ITEM, gw);
            put(gr0 + 1, g0, " Save & exit in a game to make one.", A_ITEM, gw);
        } else {
            char age[32];
            state_age(s_cont.t, age, sizeof age);
            snprintf(t, sizeof t, " %s", s_cont.title);
            put(gr0, g0, t, A_PATH, gw);
            snprintf(t, sizeof t, " %s%s%s", s_cont.sys, age[0] ? ", left " : "", age);
            put(gr0 + 1, g0, t, A_DIM, gw);
            put(gr0 + 3, g0, " A: continue where you left off", A_DIR, gw);
        }
    } else if (kind == L_STATES) {
        put(gr0, g0, " Every game's save states, with pictures.", A_ITEM, gw);
        put(gr0 + 2, g0, " A: open", A_DIR, gw);
    } else if (kind == L_SET) { /* what used to be on the top line */
        char ip[32];
        ip_str(ip, sizeof ip);
        const usb_info_t *u = usb_info();
        int r = gr0 + S_N + 1;
        snprintf(t, sizeof t, " Network  %s", ip);
        put(r, g0, t, A_DIM, gw);
        if (u->state != USB_ST_READY) {
            snprintf(t, sizeof t, " USB      %s", u->state == USB_ST_FAILED ? "device not usable"
                                               : u->state == USB_ST_ENUM ? "connecting..." : "no device");
            put(r + 1, g0, t, A_DIM, gw);
        } else /* one device a line */
            for (const char *d = u->what; *d && r + 1 <= hre(15); r++) {
                int l = (int)strcspn(d, ",");
                snprintf(t, sizeof t, " %s %.*s", d == u->what ? "USB     " : "        ", l, d);
                put(r + 1, g0, t, A_DIM, gw);
                d += l;
                while (*d == ',' || *d == ' ') d++;
            }
    }
    /* the details under the box art (rows 13-15) */
    /* (with large text: a 12x24 region of 22 x 4 cells over the pane, x 736-1008, y 428-524) */
    const int d0 = s_fine ? hc(46) : 0, dw = s_fine ? hce(62) - d0 + 1 : 22;
    const int dr0 = s_fine ? hr(13) : rg_row[RG_DETAIL], dr1 = s_fine ? hre(15) : dr0 + 3;
    const uint8_t dbg = s_fine ? 0 : 0x80; /* region cells: the pane's darkening themselves */
    if (core && s_focus_r && !s_view_setup && shortcut_list()) {
        if (!s_fine) {
            region(RG_DETAIL, TS_12, 740, 428, 22, 4);
            for (int r = dr0; r <= dr1; r++) put(r, 0, "", dbg, dw);
        }
        put(dr0, d0, shortcut_row(s_rsel)->title, A_ITEM | dbg, dw);
        put(dr0+1, d0, shortcut_row(s_rsel)->hint, A_YEAR | dbg, dw);
        put(dr0+2, d0, shortcut_row(s_rsel)->category, A_DIM | dbg, dw);
        if (dr0+3<=dr1) put(dr0+3, d0, reinstall_row(s_rsel) ? "Local setup only" : s_rsel ? "Quit to loader" : shortcut_list()==&dos_apps ? "Normal FreeDOS boot" : "Type guide for help", A_DIM | dbg, dw);
    } else if (core && s_focus_r && s_rsel >= s_view_start && s_nv) {
        const lib_game_t *g = &s_lib.g[s_view[s_rsel - s_view_start]];
        const rom_info_t *e = &g->ri;
        int line = dr0;
        if (!s_fine) {
            region(RG_DETAIL, TS_12, 740, 428, 22, 4);
            for (int r = dr0; r <= dr1; r++) put(r, 0, "", dbg, dw);
        }
#define INFO(attr, ...) do { if (line <= dr1) { snprintf(t, sizeof t, __VA_ARGS__); put(line, d0, t, (attr) | dbg, dw); } line++; } while (0)
        INFO(A_ITEM, " %s", e->name);
        if (e->year[0] || e->publisher[0])
            INFO(A_YEAR, " %s%s%s", e->year, e->year[0] && e->publisher[0] ? "  " : "", e->publisher);
        char pl[16] = "";
        if (e->players > 1) snprintf(pl, sizeof pl, "1-%d pl", e->players);
        else if (e->players == 1) snprintf(pl, sizeof pl, "1 pl");
        if (e->genre[0] || pl[0]) INFO(A_DIM, " %s%s%s", e->genre, e->genre[0] && pl[0] ? "  " : "", pl);
        INFO(A_DIM, " %s", e->file);
#undef INFO
        if (!e->art) {
            int ch = s_fine ? 16 : 32, y0 = s_fine ? 4 : 12;
            put((home_art_y() + ART_MAX_H / 2 - y0) / ch, hc(46) + (hce(62) - hc(46) + 1 - 12) / 2, "(no box art)", A_DIM, 12);
        }
    }
    /* message and hints, on the picture */
    s_on_level = kind == L_SET && s_focus_r && s_rsel == S_VOL;
    const char *msg = s_msg[0] ? s_msg : s_art.note;
    if (s_fine) put(hr(16), hc(1), msg, A_MSG, cols() - hc(1));
    else if (msg[0]) { /* with large text: 12x24 regions on rows 16 and 17 */
        region(RG_MSG, TS_12, 16, 528, 84, 1);
        put(rg_row[RG_MSG], 0, msg, A_MSG, 84);
    }
    const char *help;
    if (core && s_left[s_lsel].linux_start && !s_msg[0] && !usb_has_full_speed_keyboard())
        help = " " LINUX_KEYBOARD_MSG;
    else if (!s_focus_r)
        help = core ? " Up/Down system   A or Right: its games" : kind == L_SET ? " Up/Down pick   A or Right: open"
             : kind == L_CONT ? " Up/Down pick   A continue" : " Up/Down pick   A open";
    else if (kind == L_SET)
        help = s_rsel == S_VOL || s_rsel == S_OUTPUT || s_rsel == S_TEXT || s_rsel == S_SAVER ? " Left/Right change   B back" : " Up/Down pick   A choose   B or Left back";
    else help = " Up/Down pick   A play   B or Left back";
    if (s_fine) put(hre(17), hc(1), help, A_DIM, cols() - hc(1));
    else {
        region(RG_HINT, TS_12, 16, 560, 84, 1);
        put(rg_row[RG_HINT], 0, help, A_DIM, 84);
    }
    /* the panes: the picture darkened behind them */
    home_pane(4, 15, 1, 12);
    home_pane(3, 15, 14, core ? 44 : 62);
    if (core) home_pane(13, 15, 46, 62);
}

/* a core without files (DOSPGA), or one with system ROMs started bare (CoCo BASIC) */
static void start_core(int id)
{
    bool dos=s_left[s_lsel].dos_start && have_dos_game;
    if (shortcut_list()==app_menu) {
        core_header_t h;
        if (!storage_header(id, &h) || !linux_slot(id, &h)) {
            snprintf(s_msg, sizeof s_msg, " Linux core changed. Select it again.");
            return;
        }
        if (!usb_has_full_speed_keyboard()) {
            snprintf(s_msg, sizeof s_msg, " " LINUX_KEYBOARD_MSG);
            return;
        }
        bool reinstall=reinstall_row(s_rsel);
        if(s_view_setup || reinstall){
            if(!local_input){
                snprintf(s_msg,sizeof s_msg," Use a local keyboard or gamepad for setup");
                return;
            }
            char reason[120]={0};
            linux_approval request={.reinstall=reinstall};
            xSemaphoreGive(s_mx);
            int ok=card_setup_preview(&request,reason,sizeof reason);
            xSemaphoreTake(s_mx,portMAX_DELAY);
            if(!ok || !s_active || !s_focus_r || !s_nl || s_left[s_lsel].core!=id ||
               !s_left[s_lsel].linux_start || !setup_selected(reinstall)){
                snprintf(s_msg,sizeof s_msg," %.110s",ok?"Select Linux again":reason);
                return;
            }
            if(ok==2){
                launch(id,TL_NORMAL,-1);
                return;
            }
            setup_prompt.request=request;
            setup_prompt.id=id;
            setup_prompt.expires=esp_timer_get_time()+30000000;
            setup_prompt.earliest=0;
            setup_prompt.armed=false;
            setup_prompt.step=1;
            s_msg[0]=0;
            return;
        }
        const char *app = shortcut_row(s_rsel)->id;
        if (launch(id, TL_NORMAL, -1)) tl_launch_set(app);
        return;
    }
    char msg[160];
    static uint8_t sd[SYSROM_DESC_LEN];
    if (!dos && storage_sys_get(id, sd)) { /* a core with system ROMs starts as a launch with no file */
        launch(id, "", -1);
        return;
    }
    snprintf(s_msg, sizeof s_msg, " starting %s ...", s_left[s_lsel].name);
    render();
    if (s_active) flush_now();
    unsigned row=s_rsel;
    dos_target target={0};
    if(dos && row){
        if(row>=(unsigned)shortcut_count())return;
        if(!games)return;
        target=games->targets[row];
    }
    if (dos) {
        if (!dos_try_begin()) {
            snprintf(s_msg,sizeof s_msg," Core manager busy. Try again.");
            return;
        }
        if (!dos_still_main(id, dos_displayed_crc)) {
            dos_end();
            snprintf(s_msg,sizeof s_msg," DOS core changed. Select it again.");
            return;
        }
    }
    xSemaphoreGive(s_mx);
    bool ok = !dos || dos_prepare(row?target.path:NULL,target.args,msg,sizeof msg);
    if (ok) ok=ops_load(id,false,msg,sizeof msg);
    dos_direct=ok && dos && row;
    dos_generation=ops_generation();
    if (dos) dos_end();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    snprintf(s_msg, sizeof s_msg, " %s", msg);
    if (!ok) return;
    s_active = false;  /* the menu core is gone until reloaded */
    s_last_rom[0] = 0; /* no file: Reset game must not reload an older game's ROM into this core */
    s_last_core = id;
    /* first start of a core with system ROMs (none kept yet): keep its list, then launch it */
    char m2[120];
    bool sys = false;
    if (ops_session_begin(m2, sizeof m2)) {
        shell_reset_state();
        static sysrom_t sr[SYSROM_MAX];
        int r = shell_present(NULL) ? sysrom_read_core(sd) : -1;
        sys = r > 0 && sysrom_parse(sd, sizeof sd, sr, SYSROM_MAX) > 0;
        if (r == 0) storage_sys_put(id, NULL); /* it has none: no Start line for a core with files */
        ops_session_end();
    }
    if (sys) {
        storage_sys_put(id, sd);
        launch(id, "", -1);
        return;
    }
    /* a core that plays files and has no start of its own (NES, Atari): not
     * left running empty, back to the loader on its game list (the Start
     * line is gone now that it has said). A fileless core (DOSPGA) stays. */
    core_meta_t m;
    storage_meta_get(id, &m);
    if (!m.types[0]) return;
    char name[40];
    snprintf(name, sizeof name, "%s", s_left[s_lsel].name);
    xSemaphoreGive(s_mx);
    bool back = load_menu_core();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_last_core = -1;
    if (back) snprintf(s_msg, sizeof s_msg, " %s starts with a game: choose one", name);
    else snprintf(s_msg, sizeof s_msg, " %s starts with a game, and the menu core could not be loaded back", name);
}

static void cont_go(void)
{
    if (!s_cont.known) return;
    if (!s_cont.have) {
        snprintf(s_msg, sizeof s_msg, " Nothing to continue yet");
        return;
    }
    char rom[300];
    snprintf(rom, sizeof rom, "%s/%s", s_cont.dir, s_cont.rom);
    /* a core first (its file types), then the file itself on the card: not
     * the library, which leaves out hidden files and stops at its limits */
    int ids[CH_MAX], nc = storage_cores_for(rom, ids, CH_MAX);
    if (!nc) {
        snprintf(s_msg, sizeof s_msg, " no stored core opens %s any more (its saves: Save states)", s_cont.rom);
        return;
    }
    char m[100];
    xSemaphoreGive(s_mx);
    int there = card_file_exists(rom, m, sizeof m);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (there == 0) {
        snprintf(s_msg, sizeof s_msg, " %s is no longer on the card (its saves: Save states)", s_cont.rom);
        return;
    }
    if (there < 0) {
        snprintf(s_msg, sizeof s_msg, " %s", m);
        return;
    }
    int use = pick_core(ids, nc, s_cont.core);
    if (use >= 0) launch(use, rom, STATE_AUTO);
    else {
        ch_open(rom, ids, nc, STATE_AUTO);
        s_ch.br = false;
    }
}

static void set_fine_locked(bool fine)
{
    s_fine = fine;
    s_active = false; /* re-send core_ctrl and redraw on the next poll */
    nvs_handle_t h;
    if (nvs_open("tl", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "menu_fine", fine);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void set_choose(int k)
{
    char p[8];
    switch (s_rsel) {
    case S_CTRL: pads_open(false); break;
    case S_VOL:
        if (k == MENU_KEY_LEFT || k == MENU_KEY_RIGHT) volume_set(volume_get() + (k == MENU_KEY_RIGHT ? 1 : -1));
        break;
    case S_OUTPUT:
        if (!audio_route_set(1 + (audio_route_get() - 1 + (k == MENU_KEY_LEFT ? 2 : 1)) % 3))
            snprintf(s_msg, sizeof s_msg, " Could not save audio output");
        break;
    case S_SAVER: {
        uint8_t next = (s_saver_delay + (k == MENU_KEY_LEFT ? 3 : 1)) % 4;
        nvs_handle_t h;
        bool ok = nvs_open("tl", NVS_READWRITE, &h) == ESP_OK;
        if (ok) {
            ok = nvs_set_u8(h, "saver_delay", next) == ESP_OK && nvs_commit(h) == ESP_OK;
            nvs_close(h);
        }
        if (ok) s_saver_delay = next;
        else snprintf(s_msg, sizeof s_msg, " Could not save screensaver setting");
        break;
    }
    case S_TEXT: set_fine_locked(!s_fine); break;
    case S_CARD0:
    case S_CARD1:
        s_mode = M_CARD;
        snprintf(p, sizeof p, "%d:/", s_rsel - S_CARD0);
        open_dir(p);
        break;
    case S_REFRESH:
        s_lib_force = true;
        s_cont.force = true, s_cont.known = false;
        bg_forget(); /* background files may have changed too */
        s_bg_shown = -2, s_ent_shown = -2;
        snprintf(s_msg, sizeof s_msg, " Reading the library ...");
        break;
    case S_RESTART: {
        snprintf(s_msg, sizeof s_msg, " Restarting tangLoader ...");
        render();
        flush_now();
        if (s_art.on) art_off();
        s_restart = true;
        xSemaphoreGive(s_mx);
        bool ok = load_menu_core();
        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (!ok) {
            s_restart = false;
            snprintf(s_msg, sizeof s_msg, " the menu core could not be loaded");
        } else s_active = false;
        break;
    }
    }
}

static void pick_label(int slot, char *out, size_t n)
{
    if (slot < 0) snprintf(out, n, "Play fresh");
    else if (slot == STATE_AUTO) snprintf(out, n, "Continue from Auto");
    else snprintf(out, n, "Continue from slot %d", slot);
}

static void pick_render(void)
{
    int w = cols();
    put(2, 0, s_pick.title, A_PATH, w);
    for (int slot = -1; slot < STATE_SLOTS; slot++) {
        char label[40], age[32] = "", line[100];
        bool used = slot < 0 || s_pick.slots[slot].used;
        if (!used) snprintf(age, sizeof age, "empty");
        else if (slot >= 0) state_age(s_pick.slots[slot].time, age, sizeof age);
        pick_label(slot, label, sizeof label);
        snprintf(line, sizeof line, " %-22s %s", label, age);
        put(5 + slot, 0, line, slot == s_pick.slot ? A_SEL : used ? A_ITEM : A_DIM, w);
    }
    put(rows() - 1, 0, " Up/Down choose   A start   B back", A_HELP, w);
}

static void pick_key(int k)
{
    if (k == MENU_KEY_BACK || k == MENU_KEY_LEFT) s_pick.open = false;
    else if (k == MENU_KEY_SELECT || k == MENU_KEY_RIGHT) {
        s_pick.open = false;
        launch(s_pick.core, s_pick.path, s_pick.slot);
    } else if (k == MENU_KEY_UP || k == MENU_KEY_DOWN || k == MENU_KEY_NEXT) {
        do {
            s_pick.slot += k == MENU_KEY_UP ? -1 : 1;
            if (s_pick.slot < -1) s_pick.slot = STATE_SLOTS - 1;
            if (s_pick.slot >= STATE_SLOTS) s_pick.slot = -1;
        } while (s_pick.slot >= 0 && !s_pick.slots[s_pick.slot].used);
    }
    render();
}

static void library_play(int core, const char *path, const char *title)
{
    char msg[120];
    snprintf(s_pick.title, sizeof s_pick.title, "%s", title);
    xSemaphoreGive(s_mx);
    bool read = state_scan(path, s_pick.slots, msg, sizeof msg);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!read) {
        snprintf(s_msg, sizeof s_msg, " Could not check saves: %.88s", msg);
        return;
    }
    for (int i = 0; i < STATE_SLOTS; i++) {
        if (!s_pick.slots[i].used) continue;
        s_pick.slot = s_pick.slots[STATE_AUTO].used ? STATE_AUTO : -1;
        s_pick.core = core;
        snprintf(s_pick.path, sizeof s_pick.path, "%s", path);
        if (s_art.on) art_off();
        s_pick.open = true;
        return;
    }
    launch(core, path, -1);
}

static void home_key(int k)
{
    if (k == MENU_KEY_NEXT) k = MENU_KEY_DOWN;
    s_msg[0] = 0;
    if (!s_nl) return;
    const int kind = s_left[s_lsel].kind, n = right_n();
    if(setup_prompt.step){
        int step=setup_prompt.step;
        setup_prompt.step=0;
        int id=setup_prompt.id;
        int64_t now=esp_timer_get_time();
        if(local_input &&
           s_focus_r && kind==L_CORE && s_left[s_lsel].linux_start &&
           setup_selected(setup_prompt.request.reinstall) &&
           s_left[s_lsel].core==id && now<setup_prompt.expires){
            /* Consume an early confirmation without queuing it or extending
             * either deadline. Back and unexpected keys still cancel. */
            if(!setup_prompt.armed &&
               ((step==1 && k==MENU_KEY_RIGHT) || (step==2 && k==MENU_KEY_SELECT))){
                setup_prompt.step=step;
                return;
            }
            if(step==1 && k==MENU_KEY_RIGHT){
                setup_prompt.earliest=0;
                setup_prompt.armed=false;
                setup_prompt.step=2;
                return;
            }
            if(step==2 && k==MENU_KEY_SELECT){
                linux_approval approved=setup_prompt.request;
                launch_target(id,TL_INSTALL,-1,&approved);
                return;
            }
        }
        snprintf(s_msg,sizeof s_msg," Linux setup cancelled");
        return;
    }
    if (!s_focus_r) {
        switch (k) {
        case MENU_KEY_UP: s_lsel = (s_lsel + s_nl - 1) % s_nl, view_make(); break;
        case MENU_KEY_DOWN: s_lsel = (s_lsel + 1) % s_nl, view_make(); break;
        case MENU_KEY_RIGHT:
        case MENU_KEY_SELECT:
            if (kind == L_CONT) {
                if (k == MENU_KEY_SELECT) cont_go();
            } else if (kind == L_STATES) {
                if (k == MENU_KEY_SELECT) br_open();
            } else if (n) s_focus_r = true;
            else if (kind == L_CORE) snprintf(s_msg, sizeof s_msg, " %s has no games in the library", s_left[s_lsel].name);
            break;
        }
        return;
    }
    switch (k) {
    case MENU_KEY_UP: if (n) s_rsel = (s_rsel + n - 1) % n; break;
    case MENU_KEY_DOWN: if (n) s_rsel = (s_rsel + 1) % n; break;
    case MENU_KEY_LEFT:
        if (kind == L_SET && (s_rsel == S_VOL || s_rsel == S_OUTPUT || s_rsel == S_TEXT || s_rsel == S_SAVER)) set_choose(k);
        else s_focus_r = false;
        break;
    case MENU_KEY_BACK: s_focus_r = false; break;
    case MENU_KEY_RIGHT:
        if (kind == L_SET && (s_rsel == S_CTRL || s_rsel == S_VOL || s_rsel == S_OUTPUT || s_rsel == S_TEXT || s_rsel == S_SAVER)) set_choose(k);
        break;
    case MENU_KEY_SELECT:
        if (kind == L_SET) {
            if (s_rsel != S_VOL) set_choose(k);
        } else if (kind == L_CORE && n) {
            int id = s_left[s_lsel].core;
            pos_save();
            if (shortcut_list() || (s_view_start && s_rsel == 0)) start_core(id);
            else {
                char p[300];
                lib_path(&s_lib, s_view[s_rsel - s_view_start], p, sizeof p);
                core_meta_t m;
                if (storage_meta_get(id, &m) && is_arcade(&m)) { /* the game picks the core */
                    int a = arc_core_for(s_lib.g[s_view[s_rsel - s_view_start]].ri.file, NULL);
                    if (a >= 0) id = a;
                }
                library_play(id, p, s_lib.g[s_view[s_rsel - s_view_start]].ri.name);
            }
        }
        break;
    }
}

/* the library: (re)built when the cores, their file types, the system-ROM
 * folders or the ROM info changed, or on Refresh (s_mx held; released meanwhile) */
static void lib_service(void)
{
    if (!s_active || s_mode != M_HOME || s_br.open || chooser_open() || s_fl.open || pads_is_open()) return;
    uint32_t key[4] = {storage_gen(), rominfo_gen(), sysrom_gen(), storage_sets_gen()};
    /* A failed read (no card, card being changed) is tried again every 3 s
     * while the home screen is up, so a card inserted in the menu appears. */
    static int64_t s_lib_t, s_chk_t;
    /* A card pulled while the menu shows the library: ask the card every 2 s
     * (one short command). Gone or changed: the library goes, and the retry
     * above reads whatever card is put in. */
    if (s_lib_ok && s_lib_tried && !s_lib_force && esp_timer_get_time() - s_chk_t > 2000000 && !uxQueueMessagesWaiting(s_keys)) {
        if (!ops_menu_reserve(OPS_LIBRARY)) return;
        s_chk_t = esp_timer_get_time();
        xSemaphoreGive(s_mx);
        int c = card_check();
        ops_menu_release();
        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (c == 0) {
            printf("menu: the SD card was removed or changed\n");
            if (s_art.on) art_off();
            free(games); games=NULL;
            set_apps(NULL);
            have_dos_game=false;
            s_lib_ok = false;
            s_lib_t = esp_timer_get_time();
            snprintf(s_lib_note, sizeof s_lib_note, " No SD card. Insert one: the library is read again by itself.");
            snprintf(s_msg, sizeof s_msg, "%s", s_lib_note);
            s_cont.force = true;
            bg_forget();
            s_bg_shown = -2;
            left_make();
            render();
            return;
        }
    }
    bool retry = s_lib_tried && !s_lib_ok && esp_timer_get_time() - s_lib_t > 3000000;
    if (s_lib_tried && !s_lib_force && !retry && !memcmp(key, s_lib_key, sizeof key)) return;
    if (uxQueueMessagesWaiting(s_keys)) return;
    /* keep the selected game (by its file) across the rebuild */
    char dir[LIB_DIR_LEN] = "", file[96] = "";
    int k = s_rsel - s_view_start;
    if (s_lib_ok && s_nl && s_left[s_lsel].kind == L_CORE && k >= 0 && k < s_nv) {
        snprintf(dir, sizeof dir, "%s", s_lib.dirs[s_lib.g[s_view[k]].dir]);
        snprintf(file, sizeof file, "%s", s_lib.g[s_view[k]].ri.file);
    }
    if (!ops_menu_reserve(OPS_LIBRARY)) return;
    bool focus = s_focus_r;
    s_lib_force = false;
    if (s_art.on) art_off();
    if (!retry) { /* a quiet retry leaves the "could not be read" note up (no flicker) */
        snprintf(s_lib_note, sizeof s_lib_note, " Reading the ROMS folders ...");
        if (!s_msg[0]) snprintf(s_msg, sizeof s_msg, " Reading the library ...");
        render();
        flush_now();
    }
    char msg[120];
    s_lib_ok = false; /* the arrays are rewritten while the lock is free */
    xSemaphoreGive(s_mx);
    int n = rominfo_library_build(&s_lib, msg, sizeof msg);
    app_list *next_apps=n>=0?read_apps():NULL;
    dos_list *next_games=n>=0?read_dos():NULL;
    bool dos_ready=n>=0 && dos_installed();
    ops_menu_release();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    free(games); games=next_games;
    set_apps(next_apps);
    have_dos_game=dos_ready && next_games;
    memcpy(s_lib_key, key, sizeof key);
    s_lib_tried = true;
    s_lib_t = esp_timer_get_time();
    s_lib_ok = n >= 0;
    if (n >= 0) snprintf(s_lib_note, sizeof s_lib_note, " %s", msg);
    else if (strstr(msg, "SD card init failed")) /* no card (or not seated): one plain message, retried by itself */
        snprintf(s_lib_note, sizeof s_lib_note, " No SD card. Insert one: the library is read again by itself.");
    else snprintf(s_lib_note, sizeof s_lib_note, " The library could not be read (%.50s). Settings: Refresh library", msg);
    if (!strncmp(s_msg, " Reading the library", 20) || (retry && n >= 0 && (!strncmp(s_msg, " The library could not", 22) || !strncmp(s_msg, " No SD card", 11))))
        snprintf(s_msg, sizeof s_msg, "%s", n >= 0 && !s_lib.full ? "" : s_lib_note);
    left_make();
    if (file[0]) {
        for (int i = 0; i < s_nv; i++)
            if (!strcasecmp(s_lib.g[s_view[i]].ri.file, file) && !strcasecmp(s_lib.dirs[s_lib.g[s_view[i]].dir], dir))
                s_rsel = i + s_view_start;
        s_focus_r = focus && right_n();
    }
    render();
}

/* Discovery (tangCade docs/LOADING.md, "Kept lists, discovery and
 * updates"): an Arcade core with no kept set list for its image is loaded
 * once, held (nothing runs), its list read and kept, and the menu core
 * loaded again; the screen re-syncs twice. Only while the menu core runs,
 * on the home screen with nothing open and no key waiting: never during a
 * game. One core a pass. A list that could not be read (the FPGA, a
 * register read) keeps the core pending, tried again after Refresh library
 * or a change to the cores; a list read and found absent or broken is kept
 * as that, and not tried again for this image. (s_mx held; released meanwhile) */
static bool s_disc_failed[CORE_ID_MAX + 1];
static uint32_t s_disc_gen[CORE_ID_MAX + 1];
/* Discovery can fail without writing any set list. Publish those status
 * changes to the web catalog without triggering another storage scan. */
static portMUX_TYPE s_disc_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_disc_revision;

uint32_t menu_discovery_gen(void)
{
    portENTER_CRITICAL(&s_disc_lock);
    uint32_t revision = s_disc_revision;
    portEXIT_CRITICAL(&s_disc_lock);
    return revision;
}

bool menu_arcade_failed(int id)
{
    if (id < 0 || id > CORE_ID_MAX) return false;
    uint32_t gen = storage_gen();
    portENTER_CRITICAL(&s_disc_lock);
    bool failed = s_disc_failed[id] && s_disc_gen[id] == gen;
    portEXIT_CRITICAL(&s_disc_lock);
    return failed;
}

static void discovery_result(int id, bool failed)
{
    uint32_t gen = storage_gen();
    portENTER_CRITICAL(&s_disc_lock);
    if (failed != s_disc_failed[id] || (failed && s_disc_gen[id] != gen)) s_disc_revision++;
    s_disc_gen[id] = gen;
    s_disc_failed[id] = failed;
    portEXIT_CRITICAL(&s_disc_lock);
}

static void discovery_retry(void)
{
    portENTER_CRITICAL(&s_disc_lock);
    memset(s_disc_failed, 0, sizeof s_disc_failed);
    s_disc_revision++;
    portEXIT_CRITICAL(&s_disc_lock);
}

/* A new core's system-ROM answer (sysrom.h), read the way a launch reads it:
 * loaded, held, the descriptor at 0xF00 read, the menu core back. "None"
 * is kept too, so the question is not asked again for this image. A core
 * that could not be read is left for Refresh library or a change to the
 * cores, like an arcade core. (s_mx held; released meanwhile) */
static void sys_discover(int id)
{
    core_header_t h;
    storage_header(id, &h);
    char name[40], m2[160];
    snprintf(name, sizeof name, "%s", h.name);
    if (s_art.on) art_off();
    snprintf(s_msg, sizeof s_msg, " Setting up %s ...", name);
    render();
    flush_now();
    xSemaphoreGive(s_mx);
    static uint8_t sd[SYSROM_DESC_LEN];
    int sys = -1;
    if (ops_load(id, false, m2, sizeof m2) && ops_session_begin(m2, sizeof m2)) {
        shell_reset_state();
        if (shell_present(NULL) && shell_cmd(SH_CORE_CTRL, 1, NULL)) sys = sysrom_read_core(sd);
        ops_session_end();
    }
    printf("menu: core %d (%s): system ROMs %s\n", id, name, sys == 0 ? "none" : sys > 0 ? "read" : "could not be read");
    bool back = load_menu_core();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool ok = false;
    if (sys == 0) storage_sys_put(id, NULL), ok = true;
    else if (sys > 0 && sysrom_parse(sd, sizeof sd, (sysrom_t[SYSROM_MAX]){0}, SYSROM_MAX) >= 0) storage_sys_put(id, sd), ok = true;
    discovery_result(id, !ok);
    snprintf(s_msg, sizeof s_msg, "%s", ok ? "" : " A core could not be set up; tried again after Refresh library");
    if (!back) snprintf(s_msg, sizeof s_msg, " %s set up, but the menu core could not be loaded back", name);
    s_active = false; /* a fresh menu core: the poll redraws it */
}

static void arcade_service(void)
{
    if (!s_active || s_mode != M_HOME || s_br.open || chooser_open() || s_fl.open || pads_is_open()) return;
    if (uxQueueMessagesWaiting(s_keys)) return;
    /* this runs between every key: the cores are looked at again only after
     * a change to them or to a kept list, or Refresh library */
    static uint32_t idle_key[2];
    static bool idle;
    uint32_t key[2] = {storage_gen(), storage_sets_gen()};
    if (s_lib_force) discovery_retry(), idle = false; /* Refresh library: try again */
    if (idle && !memcmp(key, idle_key, sizeof key)) return;
    int id = -1;
    core_header_t h;
    core_meta_t m;
    for (int i = 0; i <= CORE_ID_MAX && id < 0; i++)
        if (storage_header(i, &h) && storage_meta_get(i, &m) && is_arcade(&m) &&
            storage_sets_get(i, NULL, NULL, 0) == STORAGE_SETS_NONE && !(s_disc_failed[i] && s_disc_gen[i] == storage_gen()))
            id = i;
    /* No arcade core pending: a home-screen core with files whose system-ROM
     * answer is not kept yet (installed or replaced). Asked now, as a launch
     * would, so its ROM folder is hidden and no "Start" line is guessed
     * before its first game. */
    int sid = -1;
    for (int i = 0; i <= CORE_ID_MAX && id < 0 && sid < 0; i++)
        if (storage_header(i, &h) && storage_meta_get(i, &m) && !is_arcade(&m) && m.sys[0] && m.types[0] &&
            !storage_sys_known(i) && !(s_disc_failed[i] && s_disc_gen[i] == storage_gen()))
            sid = i;
    if (sid >= 0) {
        idle = false;
        sys_discover(sid);
        return;
    }
    if (id < 0) {
        memcpy(idle_key, key, sizeof key), idle = true;
        return;
    }
    idle = false;
    storage_header(id, &h);
    char name[40];
    snprintf(name, sizeof name, "%s", h.name);
    if (s_art.on) art_off();
    snprintf(s_msg, sizeof s_msg, " Reading arcade core: %s ...", name);
    render();
    flush_now();
    xSemaphoreGive(s_mx);
    static uint8_t *text, sd[SYSROM_DESC_LEN]; /* text: AS1_BYTES, PSRAM */
    static as1_list_t *l;
    if (!l) l = heap_caps_malloc(sizeof *l, MALLOC_CAP_SPIRAM);
    if (!text) text = heap_caps_malloc(AS1_BYTES, MALLOC_CAP_SPIRAM);
    int state = STORAGE_SETS_NONE, ns = 0, bad = 0, sys = -1;
    char reason[STORAGE_SETS_REASON] = "", m2[160];
    bool loaded = l && text && ops_load(id, false, m2, sizeof m2);
    if (loaded && ops_session_begin(m2, sizeof m2)) {
        shell_reset_state();
        if (shell_present(NULL) && shell_cmd(SH_CORE_CTRL, 1, NULL)) { /* held: the machine does not run */
            int r = card_sets_read(text);
            ns = r > 0 ? as1_parse(text, AS1_BYTES, l, &bad) : 0;
            if (r > 0 && ns > 0) state = STORAGE_SETS_OK;
            else if (r >= 0) {
                state = STORAGE_SETS_BAD;
                if (ns < 0) snprintf(reason, sizeof reason, "set list broken (line %d)", bad);
                else snprintf(reason, sizeof reason, "no set list");
            }
            sys = sysrom_read_core(sd); /* kept as at any launch */
        }
        ops_session_end();
    }
    printf("menu: arcade core %d (%s): %s%s%s\n", id, name,
           state == STORAGE_SETS_OK ? "set list read" : state == STORAGE_SETS_BAD ? "no usable set list: " : "could not be read: ",
           reason, state == STORAGE_SETS_NONE ? m2 : "");
    bool back = load_menu_core();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool kept = state != STORAGE_SETS_NONE && storage_sets_put(id, state, reason, text);
    discovery_result(id, !kept);
    if (sys == 0) storage_sys_put(id, NULL);
    else if (sys > 0 && sysrom_parse(sd, sizeof sd, (sysrom_t[SYSROM_MAX]){0}, SYSROM_MAX) > 0) storage_sys_put(id, sd);
    if (state != STORAGE_SETS_NONE && !kept)
        snprintf(s_msg, sizeof s_msg, " Arcade core %s: its set list could not be saved; tried again after Refresh library", name);
    else if (state == STORAGE_SETS_OK) snprintf(s_msg, sizeof s_msg, " Arcade core %s: %d set%s", name, ns, ns == 1 ? "" : "s");
    else if (state == STORAGE_SETS_BAD) snprintf(s_msg, sizeof s_msg, " Arcade core %s: %s; its games are not listed", name, reason);
    else snprintf(s_msg, sizeof s_msg, " Arcade core %s could not be read; tried again after Refresh library", name);
    if (!back) snprintf(s_msg, sizeof s_msg, " Arcade core %s read, but the menu core could not be loaded back", name);
    s_active = false; /* a fresh menu core: the poll redraws it */
}

/* ---- background pictures (bg.c, fabric/menu/tl_gfx.v): the selected
 * entry's, shown at once when it is in the SDRAM, else loaded once the
 * keys have rested (a chunk per pass, so keys are answered in between);
 * with nothing to load, the other entries' are loaded ahead while idle.
 * A selection that moves on abandons a load: no queue of old pictures.
 * Each entry's logo and title (small, one card session) the same way,
 * before its background. */
static int s_bg_shown = -2; /* the slot on screen, -1 none, -2 unknown (write it) */
static int s_ent_shown = -2; /* the logo/title cache entry on screen, -1 none, -2 unknown */
static char s_bg_path[96];  /* the background wanted: the last system selected */
static int s_bg_dim = 0;    /* color-8 cells: the picture at 1/2 (tl_gfx.v) */
static int64_t s_bg_retry;  /* after a card error: not before then */
static bool s_bg_more;      /* a load has more to do: the task loop does not wait */
#define BG_CHUNK 128        /* sectors per step: about 80 ms of card time */

static bool bg_write(int slot) /* own session */
{
    char msg[120];
    if (ops_session_try(OPS_BG, 0, msg, sizeof msg) != OPS_OK) return false;
    shell_reset_state();
    bool ok = shell_present(NULL) && bg_show(slot, s_bg_dim);
    ops_session_end();
    return ok;
}

/* cache entry e's logo and title on screen (-1: none; own session);
 * home_render draws the text for a picture that is not there */
static bool ent_write(int e)
{
    char msg[120];
    if (ops_session_try(OPS_BG, 0, msg, sizeof msg) != OPS_OK) return false;
    shell_reset_state();
    const bg_img_t *l = e >= 0 ? bg_logo(e) : NULL, *t = e >= 0 ? bg_title(e) : NULL;
    bool lo = l && l->ok, ti = t && t->ok;
    bool ok = shell_present(NULL) &&
              (lo ? gfx_slot(GFX_LOGO, l->row, LOGO_X + (LOGO_W - l->w) / 2, (LOGO_H - l->h) / 2, l->w, l->w, l->h, true)
                  : gfx_slot_off(GFX_LOGO)) &&
              (ti ? gfx_slot(GFX_TITLE, t->row, TITLE_CX - t->w / 2, TITLE_CY - t->h / 2, t->w, t->w, t->h, true) : gfx_slot_off(GFX_TITLE));
    ops_session_end();
    if (ok) s_logo_on = lo, s_title_on = ti;
    return ok;
}

/* console: how dark color-8 cells make the picture (0 = 1/2, 1 = 3/4, 2 = 1/4, 3 = 1/8) */
void menu_bg_preview(const char *path)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    snprintf(s_bg_preview, sizeof s_bg_preview, "%s", path);
    if (s_art.on) art_off();
    render();
    xSemaphoreGive(s_mx);
}

void menu_bg_dim(int d)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_bg_dim = d & 3;
    s_bg_shown = -2; /* written again */
    xSemaphoreGive(s_mx);
}

/* Record controller polling intervals. This measures time the
 * controller was blind to a new input, not button-to-photon latency.
 * Only compare samples from the same FPGA lifetime and screen type. */
static struct ui_sample {
    int64_t last, gap, peak;
    unsigned polls;
} s_ui[2];
static int64_t s_osd_open_us = -1, s_home_started, s_bg_ready_us = -1;
static portMUX_TYPE s_ui_lock = portMUX_INITIALIZER_UNLOCKED;

static int64_t s_window_last[2], s_window_peak[2];

void menu_window_reset(void)
{
    portENTER_CRITICAL(&s_ui_lock);
    memset(s_window_last, 0, sizeof s_window_last);
    memset(s_window_peak, 0, sizeof s_window_peak);
    portEXIT_CRITICAL(&s_ui_lock);
}

static void ui_sample(bool game, bool new_run)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_ui_lock);
    struct ui_sample *u = &s_ui[game];
    if (new_run) {
        *u = (struct ui_sample){0};
        if (game) s_osd_open_us = -1; /* keep the last result through return to the loader */
    }
    if (!new_run && s_window_last[game] && now - s_window_last[game] > s_window_peak[game])
        s_window_peak[game] = now - s_window_last[game];
    s_window_last[game] = now;
    u->gap = u->last ? now - u->last : 0;
    u->last = now;
    if (u->gap > u->peak) u->peak = u->gap;
    u->polls++;
    portEXIT_CRITICAL(&s_ui_lock);
}

void menu_ui_times(char *out, size_t n)
{
    portENTER_CRITICAL(&s_ui_lock);
    struct ui_sample home = s_ui[0], game = s_ui[1];
    int64_t osd = s_osd_open_us, bg = s_bg_ready_us;
    int64_t wh = s_window_peak[0], wg = s_window_peak[1];
    portEXIT_CRITICAL(&s_ui_lock);
    snprintf(out, n, "{\"home_polls\":%u,\"home_gap_us\":%lld,\"home_peak_us\":%lld,"
             "\"game_polls\":%u,\"game_gap_us\":%lld,\"game_peak_us\":%lld,"
             "\"home_window_us\":%lld,\"game_window_us\":%lld,"
             "\"osd_open_us\":%lld,\"first_background_us\":%lld}",
             home.polls, home.gap, home.peak, game.polls, game.gap, game.peak, wh, wg, osd, bg);
}

/* s_mx held; released while the card is read */
static void bg_service(void)
{
    s_bg_more = false; /* set again below when a load has more to do */
    if (!s_active) return;
    static uint32_t theme_gen;
    if (theme_gen != rominfo_theme_gen()) { /* a theme file written or deleted from the web page */
        theme_gen = rominfo_theme_gen();
        bg_forget();
        s_bg_shown = -2, s_ent_shown = -2;
    }
    bool home = s_mode == M_HOME && !s_br.open && !chooser_open() && !s_fl.open && !pads_is_open() && !s_bg_preview[0];
    if (!home && s_ent_shown != -1 && s_ent_shown != -3) { /* logo and title belong to the plain home screen */
        if (ent_write(-1)) s_ent_shown = -3;
    }
    if (s_mode != M_HOME || s_br.open || chooser_open() || s_fl.open || pads_is_open()) return;
    if (uxQueueMessagesWaiting(s_keys) || scrolling()) return;
    const char *name = s_nl ? s_left[s_lsel].name : "";
    if (s_nl) bg_path(name, s_bg_path, sizeof s_bg_path); /* a system's, or Continue's, Settings' ... */
    const char *want = s_bg_preview[0] ? s_bg_preview : s_bg_path;
    if (!want[0]) return;
    int e = home ? bg_ent(name) : -1;
    if (home && (e != s_ent_shown || (e >= 0 && strcasecmp(s_ent_name, name)))) {
        /* the entry's logo and title (pictures, or its name as text once it is
         * known that there are none); nothing while they are being looked for */
        if (ent_write(e)) {
            s_ent_shown = e;
            snprintf(s_ent_name, sizeof s_ent_name, "%s", e >= 0 ? name : "");
            render();
        }
    }
    int slot = bg_slot(want);
    int display = slot < 0 && home && !bg_missing(want) ? BG_LOADING : slot;
    if (display != s_bg_shown && bg_write(display)) {
        s_bg_shown = display;
        if (home && display >= 0 && s_home_started) {
            int64_t elapsed = esp_timer_get_time() - s_home_started;
            portENTER_CRITICAL(&s_ui_lock);
            s_bg_ready_us = elapsed;
            portEXIT_CRITICAL(&s_ui_lock);
            s_home_started = 0;
        } else if (home && display == -1) s_home_started = 0;
    }
    int64_t now = esp_timer_get_time(), rest = now - s_art.last_key;
    if (now < s_bg_retry) return;
    char msg[160];
    int ent_load = -1; /* a left entry whose logo and title to load */
    char target[96] = "";
    if (home && e < 0) {
        if (rest < 250000) return; /* the selection may still move */
        ent_load = s_lsel;
    } else if (slot < 0 && !bg_missing(want)) {
        if (rest < 250000) return;
        snprintf(target, sizeof target, "%s", want);
    } else if (rest >= 1000000 && !s_bg_preview[0]) { /* ahead of time, while idle: the other entries (as many as fit) */
        for (int i = 0; i < s_nl && i < GFX_ENT_N - 1 && ent_load < 0; i++)
            if (bg_ent(s_left[i].name) < 0) ent_load = i;
        for (int i = 0, k = 0; i < s_nl && ent_load < 0 && !target[0]; i++) {
            char p[96];
            bg_path(s_left[i].name, p, sizeof p);
            if (bg_missing(p)) continue;
            if (k++ >= BG_SLOTS - 1) break; /* as many as fit, one slot kept for the one on screen */
            if (bg_slot(p) < 0) snprintf(target, sizeof target, "%s", p);
        }
    }
    if (ent_load >= 0) {
        char en[40];
        snprintf(en, sizeof en, "%s", s_left[ent_load].name);
        if (!ops_menu_reserve(OPS_BG)) return;
        int keep = s_ent_shown;
        xSemaphoreGive(s_mx);
        int r = bg_ent_load(en, keep, msg, sizeof msg);
        ops_menu_release();
        xSemaphoreTake(s_mx, portMAX_DELAY);
        printf("menu: pictures: %s\n", msg);
        s_bg_more = true; /* the next pass soon: its background, or the next entry */
        if (r < 0) {
            s_bg_retry = esp_timer_get_time() + 5000000, s_bg_more = false;
            if (strcasecmp(s_ent_failed, en)) { /* its name as text until a retry works */
                snprintf(s_ent_failed, sizeof s_ent_failed, "%s", en);
                render();
            }
        } else if (!strcasecmp(s_ent_failed, en)) s_ent_failed[0] = 0;
        return;
    }
    if (!target[0]) return;
    if (!ops_menu_reserve(OPS_BG)) return;
    int keep = s_bg_shown;
    s_bg_more = false;
    xSemaphoreGive(s_mx);
    int r = bg_step(target, BG_CHUNK, keep, msg, sizeof msg);
    ops_menu_release();
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_bg_more = r == BG_MORE;
    if (r == BG_DONE || r == BG_MISSING) printf("menu: background: %s\n", msg);
    if (r == BG_ERROR) {
        printf("menu: background: %s (again in 5 s)\n", msg);
        s_bg_retry = esp_timer_get_time() + 5000000;
    }
}

/* Continue: the newest automatic state on the card (s_mx held; released meanwhile) */
static void cont_service(void)
{
    if (s_cont.known || !s_active || s_mode != M_HOME || s_br.open || chooser_open() || s_fl.open || pads_is_open()) return;
    if (uxQueueMessagesWaiting(s_keys)) return;
    static state_game_t *g;
    static int cap;
    char msg[120];
    bool force = s_cont.force;
    s_cont.force = false;
    xSemaphoreGive(s_mx);
    int n = state_index_copy(&g, &cap, force, msg, sizeof msg);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_cont.known = true;
    s_cont.have = false;
    int best = -1;
    for (int i = 0; i < n; i++)
        if (g[i].used & 1 << STATE_AUTO && g[i].rom[0] && (best < 0 || g[i].t[STATE_AUTO] > g[best].t[STATE_AUTO])) best = i;
    if (best >= 0) {
        s_cont.have = true;
        snprintf(s_cont.title, sizeof s_cont.title, "%s", g[best].title);
        snprintf(s_cont.dir, sizeof s_cont.dir, "%s", g[best].dir);
        snprintf(s_cont.rom, sizeof s_cont.rom, "%s", g[best].rom);
        s_cont.core = g[best].core;
        s_cont.t = g[best].t[STATE_AUTO];
        state_core_name(g[best].core, s_cont.sys, sizeof s_cont.sys);
    }
    if (s_nl && s_left[s_lsel].kind == L_CONT) render();
}

/* after a restart of the menu core (Restart tangLoader): from the top */
static void home_reset(void)
{
    memset(s_pos, 0, sizeof s_pos);
    s_view_core = -2;
    s_lsel = s_ltop = 0;
    s_focus_r = false;
    s_cont.known = false;
    s_lib_tried = false; /* a restart reads the card again, as Refresh does */
    s_msg[0] = 0;
    home_show(-3);
    left_make();
}

static const char *home_sel_name(char *name, size_t n)
{
    name[0] = 0;
    if (!s_nl) return name;
    int kind = s_left[s_lsel].kind;
    if (!s_focus_r) snprintf(name, n, "%s", s_left[s_lsel].name);
    else if (kind == L_SET) set_label(s_rsel, name, n);
    else if (kind == L_CORE && shortcut_list()) snprintf(name, n, "%s", s_view_setup ? (setup_new() ? "Set up Linux" : "Continue Linux") : shortcut_row(s_rsel)->title);
    else if (kind == L_CORE && s_view_start && s_rsel == 0) snprintf(name, n, "Start %s", s_left[s_lsel].name);
    else if (kind == L_CORE && s_lib_ok && s_rsel - s_view_start < s_nv) snprintf(name, n, "%s", s_lib.g[s_view[s_rsel - s_view_start]].ri.name);
    return name;
}

static void act(int k)
{
    if (s_bg_preview[0]) { /* any key ends a preview */
        s_bg_preview[0] = 0;
        s_bg_shown = -2;
        render();
        return;
    }
    if (s_br.open) {
        br_key(k);
        return;
    }
    if (s_pick.open) {
        pick_key(k);
        return;
    }
    if (s_ch.open) {
        ch_key(k);
        return;
    }
    if (s_fl.open) {
        fl_key(k);
        return;
    }
    if (k == MENU_KEY_NEXT) k = MENU_KEY_DOWN;
    if (pads_is_open()) { /* handled in the next poll (inside a session) */
        s_pads_keys |= k == MENU_KEY_UP ? 1 << USB_PAD_UP : k == MENU_KEY_DOWN ? 1 << USB_PAD_DOWN
                     : k == MENU_KEY_SELECT ? 1 << USB_PAD_A : k == MENU_KEY_BACK ? 1 << USB_PAD_B
                     : k == MENU_KEY_LEFT ? 1 << USB_PAD_LEFT : k == MENU_KEY_RIGHT ? 1 << USB_PAD_RIGHT : 0;
        return;
    }
    if (s_mode == M_HOME) {
        home_key(k);
        if (s_active) art_check();
        render();
        return;
    }
    /* the card browser: Left = back, Right = open */
    if (k == MENU_KEY_LEFT) k = MENU_KEY_BACK;
    if (k == MENU_KEY_RIGHT) k = MENU_KEY_SELECT;
    switch (k) {
    case MENU_KEY_DOWN:
        if (s_n) s_sel = (s_sel + 1) % s_n;
        break;
    case MENU_KEY_UP:
        if (s_n) s_sel = (s_sel + s_n - 1) % s_n;
        break;
    case MENU_KEY_BACK:
        go_up();
        break;
    case MENU_KEY_SELECT: {
        if (!s_n) break;
        item_t *it = &s_items[s_sel];
        char p[260];
        switch (it->kind) {
        case K_UP_DIR: go_up(); break;
        case K_DIR:
            if (strlen(s_path) + strlen(it->name) + 2 > sizeof p) {
                snprintf(s_msg, sizeof s_msg, " path too long");
                break;
            }
            snprintf(p, sizeof p, "%s%s%s", s_path, s_path[strlen(s_path) - 1] == '/' ? "" : "/", it->name);
            open_dir(p);
            break;
        case K_FILE: {
            int ids[CH_MAX], nc = storage_cores_for(it->name, ids, CH_MAX);
            if (!nc) {
                no_core_msg(s_msg, sizeof s_msg, it->name);
                break;
            }
            snprintf(p, sizeof p, "%s%s%s", s_path, s_path[strlen(s_path) - 1] == '/' ? "" : "/", it->name);
            if (nc == 1) {
                launch(ids[0], p, -1);
                break;
            }
            ch_open(p, ids, nc, -1); /* more than one core opens it: ask */
            if (s_art.on) art_off(); /* the list covers the art panel */
            break;
        }
        }
        break;
    }
    }
    if (s_active) art_check();
    render();
}

/* ------------------------------------------------------------------ poll / flush */
/* One writer (menu task). Publish a complete OSD-exit sample after the
 * replacement menu's text and layout have both reached the core. */
static struct return_sample {
    int64_t start, battery, state, lookup, loaded, text;
    int spi_khz;
} s_return, s_last_return;
static portMUX_TYPE s_return_lock = portMUX_INITIALIZER_UNLOCKED;

void menu_return_times(char *out, size_t n)
{
    portENTER_CRITICAL(&s_return_lock);
    struct return_sample r = s_last_return;
    portEXIT_CRITICAL(&s_return_lock);
    snprintf(out, n, "{\"available\":%s,\"start_us\":%lld,\"battery_ms\":%lld,"
             "\"state_ms\":%lld,\"lookup_ms\":%lld,\"load_ms\":%lld,\"first_text_ms\":%lld,\"direct_spi_khz\":%d}",
             r.text ? "true" : "false", r.start, (r.battery - r.start) / 1000,
             (r.state - r.battery) / 1000, (r.lookup - r.state) / 1000,
             (r.loaded - r.lookup) / 1000, (r.text - r.start) / 1000, r.spi_khz);
}

static bool flush(void)
{
    uint8_t chunk[512];
    for (int r = 0; r < ROWS_MAX; r += 2) {
        uint64_t m = 3ULL << r;
        if (!(s_dirty & m)) continue;
        int n = r + 1 < ROWS_MAX ? 2 : 1;
        /* During imports trim unchanged whole cells. A fresh core still
         * gets the normal full refresh. Keep a failed pair dirty for retry. */
        if (card_importing() && s_dirty != ~0ULL) {
            for (int j = r; j < r + n; j++) {
                uint8_t *now = s_scr[j], *old = s_sent[j];
                int lo = 0, hi = ROW_BYTES;
                while (lo < hi && now[lo] == old[lo]) lo++;
                if (lo == hi) continue;
                while (hi > lo && now[hi-1] == old[hi-1]) hi--;
                lo &= ~1;
                hi = (hi + 1) & ~1;
                memcpy(chunk, now + lo, hi - lo);
                if (!shell_stream_to_core(j * ROW_BYTES + lo, chunk, hi - lo)) return false;
                memcpy(old + lo, chunk, hi - lo);
            }
            s_dirty &= ~m;
            continue;
        }
        memcpy(chunk, s_scr[r], ROW_BYTES * n);
        if (!shell_stream_to_core((uint32_t)r * ROW_BYTES, chunk, ROW_BYTES * n)) return false;
        memcpy(s_sent[r], chunk, ROW_BYTES * n);
        s_dirty &= ~m;
    }
    /* the regions after their text (tl_text.v takes them at once) */
    for (int k = 0; k < RG_N && (s_dirty & RG_DIRTY); k++) {
        if (!memcmp(&s_rg[k], &s_rg_sent[k], sizeof s_rg[k])) continue;
        const rg_t *g = &s_rg[k];
        uint8_t b[12] = {g->x0 & 0xFF, g->x0 >> 8, g->x1 & 0xFF, g->x1 >> 8, g->y0 & 0xFF, g->y0 >> 8,
                         g->y1 & 0xFF, g->y1 >> 8, g->size, g->row, 0, g->on};
        bool ok = g->on ? shell_stream_to_core(RG_REGS + 16u * k, b, sizeof b)
                        : shell_stream_to_core(RG_REGS + 16u * k + 11, &b[11], 1);
        if (!ok) return false;
        s_rg_sent[k] = *g;
    }
    s_dirty &= ~RG_DIRTY;
    if (s_return.loaded && s_active) {
        s_return.text = esp_timer_get_time();
        portENTER_CRITICAL(&s_return_lock);
        s_last_return = s_return;
        portEXIT_CRITICAL(&s_return_lock);
        s_return.loaded = 0;
    }
    return true;
}

/* Push the screen now (own session); used just before the menu core goes away. */
static void flush_now(void)
{
    char msg[120];
    if (!ops_session_begin(msg, sizeof msg)) return;
    shell_reset_state();
    if (shell_present(NULL)) flush();
    ops_session_end();
}

typedef struct {
    int s1_count, s2_count;
    bool s2_track, s2_fired;
    int64_t s2_t0, s1_t0, s1_next;
    bool init;
} btn_t;
static btn_t s_btn;

/* Turn the core's press counters/held bits into keys. */
static void buttons(uint32_t st)
{
    int c1 = st & 0xF, c2 = (st >> 4) & 0xF;
    bool h1 = st & 0x100, h2 = st & 0x200;
    int64_t now = esp_timer_get_time();
    if (!s_btn.init) {
        s_btn = (btn_t){.s1_count = c1, .s2_count = c2, .init = true};
        return;
    }
    int d1 = (c1 - s_btn.s1_count) & 0xF, d2 = (c2 - s_btn.s2_count) & 0xF;
    s_btn.s1_count = c1;
    s_btn.s2_count = c2;
    for (int i = 0; i < d1; i++) xQueueSend(s_keys, &(int){MENU_KEY_NEXT}, 0);
    if (h1) {
        if (!s_btn.s1_t0) s_btn.s1_t0 = now, s_btn.s1_next = now + 500000;
        else if (now >= s_btn.s1_next) {
            xQueueSend(s_keys, &(int){MENU_KEY_NEXT}, 0);
            s_btn.s1_next = now + 120000;
        }
    } else
        s_btn.s1_t0 = 0;
    if (h2) {
        if (!s_btn.s2_track) s_btn.s2_track = true, s_btn.s2_fired = false, s_btn.s2_t0 = now;
        else if (!s_btn.s2_fired && now - s_btn.s2_t0 > 800000) {
            xQueueSend(s_keys, &(int){MENU_KEY_BACK}, 0);
            s_btn.s2_fired = true;
        }
    } else if (s_btn.s2_track) {
        if (!s_btn.s2_fired) xQueueSend(s_keys, &(int){MENU_KEY_SELECT}, 0);
        s_btn.s2_track = false;
    } else
        for (int i = 0; i < d2; i++) xQueueSend(s_keys, &(int){MENU_KEY_SELECT}, 0);
}

static uint16_t s_pad_prev;
static int64_t s_pad_rep;

/* Up/Down held on the pad, or S1 held: the list is scrolling (no box art yet) */
static bool scrolling(void)
{
    return (s_pad_prev != 0xFFFF && (s_pad_prev & ((1 << USB_PAD_UP) | (1 << USB_PAD_DOWN)))) || s_btn.s1_t0;
}

/* Pad -> keys. 'pr' is the fabric's press latch and counts (every press since
 * the last read, so quick taps are neither lost nor merged); 'pad' is the held
 * state, for repeat. Directions send one key per press. */
static void usb_pad_keys(uint16_t pad, const uint8_t pr[6])
{
    uint16_t pressed = pr[0] | pr[1] << 8;
    uint16_t down = pressed | (pad & ~s_pad_prev);
    int64_t now = esp_timer_get_time();
    static const int dk[4][2] = {{USB_PAD_UP, MENU_KEY_UP}, {USB_PAD_DOWN, MENU_KEY_DOWN},
                                 {USB_PAD_LEFT, MENU_KEY_LEFT}, {USB_PAD_RIGHT, MENU_KEY_RIGHT}};
    for (int i = 0; i < 4; i++) {
        int n = usb_press_n(pr, dk[i][0]);
        if (!n && (down & (1 << dk[i][0]))) n = 1;
        while (n--) xQueueSend(s_keys, &dk[i][1], 0);
    }
    if (down & ((1 << USB_PAD_A) | (1 << USB_PAD_START))) xQueueSend(s_keys, &(int){MENU_KEY_SELECT}, 0);
    if (down & (1 << USB_PAD_B)) xQueueSend(s_keys, &(int){MENU_KEY_BACK}, 0);
    /* held repeat: up/down always, left/right only on the Volume line (never repeat Back/Open) */
    uint16_t rep = (1 << USB_PAD_UP) | (1 << USB_PAD_DOWN) | (s_on_level ? (1 << USB_PAD_LEFT) | (1 << USB_PAD_RIGHT) : 0);
    if (down & rep) s_pad_rep = now + 400000;
    else if ((pad & rep) && now >= s_pad_rep) {
        int k = pad & (1 << USB_PAD_UP) ? MENU_KEY_UP : pad & (1 << USB_PAD_DOWN) ? MENU_KEY_DOWN
              : pad & (1 << USB_PAD_LEFT) ? MENU_KEY_LEFT : MENU_KEY_RIGHT;
        xQueueSend(s_keys, &k, 0);
        s_pad_rep = now + 90000;
    }
    s_pad_prev = pad;
}

/* One poll: returns the delay before the next one (ms). */
/* poll timing (us), for 'menu' on the console */
static int64_t s_t_sess, s_t_id, s_t_usb, s_t_pad, s_t_flush, s_t_end, s_t_total;
static uint32_t s_t_n;

/* web page save/load (menu_state_op), done here so it never meets the in-game menu */
static struct {
    bool save;
    int slot;
    bool ok;
    char msg[160];
} s_req;
static volatile bool s_req_pending;
static SemaphoreHandle_t s_req_done, s_req_one;
static bool s_game;

static void req_reply(bool ok, const char *msg)
{
    s_req.ok = ok;
    if (msg) snprintf(s_req.msg, sizeof s_req.msg, "%s", msg);
    s_req_pending = false;
    xSemaphoreGive(s_req_done);
}

/* Inside the poll's session; ends it. */
static void state_request(bool shell, bool menu)
{
    int sup = !shell || menu || !s_last_rom[0] ? -2 : state_support();
    if (sup != 1 || osd_is_open()) {
        ops_session_end();
        req_reply(false, sup == -2 ? "no game is running" : sup == -1 ? "the running core has no save states"
                         : sup == 0 ? "this game has no save states"
                         : "the in-game menu is open: close it first");
        return;
    }
    bool paused = shell_cmd(SH_CORE_CTRL, 2, NULL); /* pause, as the in-game menu does (no menu shown) */
    ops_session_end();
    if (!paused) {
        req_reply(false, "the game could not be paused");
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    char m[160];
    bool ok = s_req.save ? state_save(s_last_rom, s_req.slot, m, sizeof m) : state_load(s_last_rom, s_req.slot, m, sizeof m);
    char m2[120];
    if (ops_session_begin(m2, sizeof m2)) {
        shell_reset_state();
        shell_cmd(SH_CORE_CTRL, 0, NULL);
        ops_session_end();
    }
    printf("menu: web %s slot %d: %s\n", s_req.save ? "save" : "load", s_req.slot, m);
    req_reply(ok, m);
}

bool menu_state_op(bool save, int slot, char *msg, size_t n)
{
    xSemaphoreTake(s_req_one, portMAX_DELAY);
    xSemaphoreTake(s_req_done, 0); /* a late reply from a request that timed out */
    s_req.save = save;
    s_req.slot = slot;
    s_req.msg[0] = 0;
    s_req_pending = true;
    bool got = xSemaphoreTake(s_req_done, pdMS_TO_TICKS(20000)) == pdTRUE;
    bool ok = got && s_req.ok;
    if (got) snprintf(msg, n, "%s", s_req.msg);
    else {
        s_req_pending = false;
        snprintf(msg, n, "the board did not get to it (menu polling off, or the JTAG lines busy)");
    }
    xSemaphoreGive(s_req_one);
    return ok;
}

bool menu_game_running(void) { return s_game; }

/* web page "Play" (menu_play): start a game from a save state, done here
 * like the TV browser's select */
static struct {
    int id, slot;
    char rom[260];
    bool ok;
    char msg[160];
} s_play;
static volatile bool s_play_pending;
enum { MENU_WAKE_PLAY = 0 }; /* queue wake only; button codes start at 1 */

typedef struct {
    uint8_t *image;
    size_t size;
    char msg[120];
} shot_request_t;
static QueueHandle_t s_shots;
static SemaphoreHandle_t s_shot_done;

bool menu_screenshot(uint8_t **image, size_t *size, char *msg, size_t n)
{
    shot_request_t result = {0}, *request = &result;
    xSemaphoreTake(s_req_one, portMAX_DELAY);
    xQueueSend(s_shots, &request, portMAX_DELAY);
    xQueueSend(s_keys, &(int){MENU_WAKE_PLAY}, 0);
    if (xSemaphoreTake(s_shot_done, pdMS_TO_TICKS(5000)) != pdTRUE) {
        if (xQueueReceive(s_shots, &request, 0) == pdTRUE)
            snprintf(result.msg, sizeof result.msg, "Loader busy; try again");
        else
            xSemaphoreTake(s_shot_done, portMAX_DELAY); /* poll owns the request until capture finishes */
    }
    xSemaphoreGive(s_req_one);
    *image = result.image;
    *size = result.size;
    snprintf(msg, n, "%s", result.msg);
    return result.image != NULL;
}

static bool play_pending(void) { return s_play_pending; }

/* Inside the poll's session; ends it. */
static void play_request(bool shell, bool menu)
{
    if (shell && !menu && osd_is_open()) {
        ops_session_end();
        snprintf(s_play.msg, sizeof s_play.msg, "the in-game menu is open: close it first");
        s_play.ok = false;
    } else {
        bool due = shell && !menu && shell_version() >= 3 && save_final(false); /* the game's battery save first, as Exit does */
        ops_session_end();
        if (due) save_flush();
        xSemaphoreTake(s_mx, portMAX_DELAY);
        s_br.open = false;
        s_br.page = -1;
        s_pick.open = false;
        s_ch.open = false;
        s_fl.open = false;
        if (s_art.on) s_art.on = false, s_art.shown = -1; /* the menu core goes away with it */
        bool ok = launch(s_play.id, s_play.rom, s_play.slot);
        if (ok) s_game = true; /* before the next poll says so: the page asks right away */
        snprintf(s_play.msg, sizeof s_play.msg, "%s", s_msg[0] == ' ' ? s_msg + 1 : s_msg);
        s_play.ok = ok;
        xSemaphoreGive(s_mx);
    }
    printf("menu: web play: %s\n", s_play.msg);
    s_play_pending = false;
    xSemaphoreGive(s_req_done);
}

bool menu_play(int id, const char *rom, int slot, char *msg, size_t n)
{
    xSemaphoreTake(s_req_one, portMAX_DELAY);
    xSemaphoreTake(s_req_done, 0);
    s_play.id = id;
    s_play.slot = slot;
    snprintf(s_play.rom, sizeof s_play.rom, "%s", rom);
    s_play.msg[0] = 0;
    s_play_pending = true;
    xQueueSend(s_keys, &(int){MENU_WAKE_PLAY}, 0);
    bool trial = !strcasecmp(rom,TL_NORMAL) || !strcasecmp(rom,TL_INSTALL);
    bool got = xSemaphoreTake(s_req_done, pdMS_TO_TICKS(trial ? 180000 : 30000)) == pdTRUE;
    bool ok = got && s_play.ok;
    if (got) snprintf(msg, n, "%s", s_play.msg);
    else {
        s_play_pending = false;
        snprintf(msg, n, "the board did not get to it (menu polling off, or the JTAG lines busy)");
    }
    xSemaphoreGive(s_req_one);
    return ok;
}

/* Reset game failed: the core may be held (a stream cut short, a file the
 * core refused). The menu core comes back with the reason, and the
 * failed-launch screen when the file or the core gave one, as after a
 * failed launch (launch()). Outside any session; takes s_mx. */
static void reset_failed(const char *m2)
{
    char why[120];
    if (card_launch_reason()[0]) snprintf(why, sizeof why, "%s", card_launch_reason());
    else if (card_launch_status() & 2)
        snprintf(why, sizeof why, "%s", card_launch_core_msg()[0] ? card_launch_core_msg() : "the core cannot run this file");
    else if (card_launch_streamed())
        snprintf(why, sizeof why, "the core did not take it (status 0x%04lX)", (unsigned long)card_launch_status());
    else snprintf(why, sizeof why, "it could not be loaded again (console: %.60s)", m2);
    const char *name = strrchr(s_last_rom, '/');
    name = name ? name + 1 : s_last_rom[0] ? s_last_rom : "the core";
    printf("menu: reset of %s failed: %s; back to the menu core\n", name, why);
    int mid = find_core("menu");
    char m3[120];
    if (mid >= 0) ops_load(mid, false, m3, sizeof m3);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    snprintf(s_msg, sizeof s_msg, " %s: %s", name, why);
    if (s_last_core >= 0 && ((card_launch_status() & 2) || card_launch_reason()[0])) fl_open(s_last_core, s_last_rom, -1, why);
    s_active = false;
    xSemaphoreGive(s_mx);
}

/* Called by the sole bus owner between completed SD sector operations.
 * Never wait for the model lock here: the menu may itself be awaiting ops.
 * Only the menu task interprets keys. No nested sessions or FAT calls. */
void menu_import_pulse(void)
{
    if (!s_mx || !s_keys || !s_enabled || xSemaphoreTake(s_mx, 0) != pdTRUE) return;
    uint32_t st, hi;
    uint8_t pr[6];
    if (s_active && s_mode == M_HOME && !s_saver && !s_wake_release &&
        !s_br.open && !s_pick.open && !s_ch.open && !s_fl.open &&
        !pads_is_open() && !s_bg_preview[0] && !s_play_pending &&
        shell_cmd(SH_STATUS, 0, &st) && (st >> 24) == MENU_CORE_ID) {
        if (usb_info()->state == USB_ST_READY && uxQueueSpacesAvailable(s_keys) >= 16 &&
            shell_cmd(SH_INFO_HI, 0, &hi) && shell_creg_read(0x024, pr, sizeof pr)) {
            ui_sample(false, false);
            uint16_t held = (uint16_t)(hi >> 8);
            if (held || pr[0] || pr[1]) s_activity = esp_timer_get_time();
            usb_pad_keys(held, pr);
        }
        if (s_dirty && !flush()) printf("menu: import redraw failed\n");
    }
    xSemaphoreGive(s_mx);
}

static int poll(bool *contended)
{
    char msg[120];
    if (!s_enabled && !lease_active()) return 1000;
    int64_t t0 = esp_timer_get_time(), t1;
    /* Power-loss recovery (one rule): once the FPGA has been seen, two polls
     * in a row without it (lines failing the probe, or no ID code) mean the
     * Nano lost power or was reset behind the S3's back. When it answers
     * again, the S3 restarts: the boot path rebuilds everything (card,
     * library, menu screen, USB, caches) the way a cold start does, instead
     * of each cache being invalidated on its own. The S3's own loads hold
     * the ops lock, so they never reach this; a busy lock is not a loss. */
    static bool s_seen_live;
    static int s_gone_polls;
    ops_result_t result = ops_session_try(OPS_POLL, card_importing() ? 10 : 200, msg, sizeof msg);
    if (result == OPS_BUSY) {
        startup.stage = "busy";
        *contended = true;
        return 20;
    }
    if (result == OPS_BUS) {
        startup.stage = "bus";
        if (s_seen_live && ++s_gone_polls == 2)
            printf("menu: the FPGA is gone (lines failed the probe): the S3 restarts when it is back\n");
        return s_gone_polls >= 2 ? 500 : 2000;
    }
    t1 = esp_timer_get_time();
    s_t_sess += t1 - t0;
    shell_reset_state();
    uint32_t st = 0;
    static uint32_t gen_seen;
    static bool new_game = true;
    if (ops_generation() != gen_seen) { /* the FPGA was reloaded: redraw, restart USB */
        gen_seen = ops_generation();
        new_game = true;
        s_active = false;
        usb_core_changed();
        osd_forget();
    }
    startup.stage = "shell";
    bool shell = shell_present(NULL);
    bool have_st = shell && shell_version() >= 2 && shell_cmd(SH_STATUS, 0, &st);
    bool menu = have_st && ((st >> 24) & 0xFF) == MENU_CORE_ID;
    startup.stage = !have_st ? "no_status" : menu ? "menu" : "game";
    silent_sample(!shell && lease_attachable(),(unsigned)(esp_timer_get_time()/1000));
    int live_flags=0;
    if (lease_active()) {
        static unsigned blank_polls;
        if (!shell && session_blank()) {
            bool retry=++blank_polls==2;
            ops_session_end();
            if (retry) ops_blank_menu(msg,sizeof msg);
            return 500;
        }
        blank_polls=0;
        // Never enter general recovery on a failed probe.
        if (!have_st || !session_recover(st>>24,&live_flags,osd_sd_active())) {
            ops_session_end();
            return 250;
        }
        if (!lease_active()) {
            ops_session_end();
            if (!menu) ops_load(0,false,msg,sizeof msg);
            return 100;
        }
        s_gone_polls=0;
    }
    /* Recovery: no shell answers and the FPGA is not configured at all (a bad
     * image in the Nano flash, or a failed load): load core 0, the boot
     * default, from the S3. A configured core without a shell (DOSPGA) is
     * left alone, and so is an FPGA that is not answering. Two polls apart
     * (the flash boot is well under a second), once per blank spell, so a bad core 0 cannot loop. */
    static int s_blank_polls;
    static bool s_recover_tried;
    /* An FPGA that does not answer on JTAG (no power yet, or mid power-up)
     * is not "blank": skip the poll so the attempt waits until it is live.
     * Its status is only trusted once the ID code reads back. */
    bool live = shell || gw_idcode() == GW2AR18_IDCODE;
    if (!live && s_seen_live && ++s_gone_polls == 2)
        printf("menu: the FPGA is gone (no ID code): the S3 restarts when it is back\n");
    if (live) {
        if (s_gone_polls >= 2) {
            ops_session_end();
            printf("menu: the FPGA is back after a loss: restarting the S3\n");
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(100));
            esp_restart();
        }
        s_gone_polls = 0;
        s_seen_live = true;
    }
    static uint32_t fault_seen;
    if (ops_fault_generation() != fault_seen) { /* a shell transfer failed: the core may have restarted; redraw */
        fault_seen = ops_fault_generation();
        s_active = false;
        usb_core_changed();
        osd_forget();
    }
    bool configured = shell || (live && (gw_status() & GW_STATUS_DONE_FINAL));
    if (!live) {
        s_blank_polls = 0;
    } else if (configured) {
        s_blank_polls = 0;
        s_recover_tried = false;
    } else if (++s_blank_polls >= 2 && !s_recover_tried) {
        s_recover_tried = true;
        ops_session_end();
        char m2[160];
        printf("menu: the FPGA is not configured: loading core 0 from the S3 (recovery)\n");
        bool ok = ops_load(0, false, m2, sizeof m2);
        printf("menu: recovery %s: %s\n", ok ? "done" : "FAILED", m2);
        if (ok) {
            xSemaphoreTake(s_mx, portMAX_DELAY);
            snprintf(s_msg, sizeof s_msg, " FPGA was blank: loaded core 0 from the S3. Re-promote it.");
            xSemaphoreGive(s_mx);
        }
        return 100;
    }
    s_game = shell && !menu;
    shot_request_t *shot;
    if (xQueueReceive(s_shots, &shot, 0) == pdTRUE) {
        if (!s_game) snprintf(shot->msg, sizeof shot->msg, "Launch a game to take a screenshot");
        else if (osd_is_open() && !osd_can_capture())
            snprintf(shot->msg, sizeof shot->msg, "Finish the save-state selection before capturing");
        else state_screenshot(osd_is_open(), &shot->image, &shot->size, shot->msg, sizeof shot->msg);
        ops_session_end();
        xSemaphoreGive(s_shot_done);
        return 20;
    }
    if (s_req_pending) { /* save/load from the web page: ends the session itself */
        state_request(shell, menu);
        return 20;
    }
    if (s_play_pending) { /* play from a state, from the web page: ends the session itself */
        play_request(shell, menu);
        return 100;
    }
    int64_t t2 = esp_timer_get_time();
    s_t_id += t2 - t1;
    int next = 50;
    bool save_due = false;
    if (!menu) {
        if (s_active || !shell) usb_core_changed();
        s_active = false;
        static int64_t next_service;
        if (have_st) ui_sample(true, new_game);
        /* More frequent hotkey checks need not multiply the controller,
         * settings and battery work done while playing. */
        bool hotkey = (have_st && (st & SH_RESP_MENU)) || osd_take_open();
        bool service = new_game || t2 >= next_service || hotkey || osd_is_open();
        if (have_st) new_game = false;
        if (service && shell && shell_version() >= 3) {
            usb_service(play_pending); /* game cores: pad set-up works there too */
            volume_service();
            if (have_st) picture_service((int)((st >> 24) & 0xFF));
            if (have_st) turbo_service((int)((st >> 24) & 0xFF));
            save_due = save_poll();
            next_service = t2 + (usb_info()->state == USB_ST_READY ? 250000 : 100000);
        }
        /* SH_RESP_MENU is latched by the FPGA. Check it on the same
         * cadence as an open OSD, even with an already configured pad. */
        next = !shell ? 1000 : have_st ? 50 : 100;
        osd_action_t act = OSD_NONE;
        const char *exit_reason = " ";
        // Probe only on a core menu event. Unsupported registers return -1.
        if (osd_sd_active() || lease_checking()) {
            next=50;
        } else if ((live_flags&128) && !(live_flags&32)) {
            shell_cmd(SH_FLAGS_CLR,1,NULL);
            act=OSD_EXIT;
        } else if ((live_flags&32) || (have_st && (st & SH_RESP_MENU) && shell_version() >= 3 &&
            reload_requested((uint8_t)(st >> 24)))) {
            if (!shell_cmd(SH_FLAGS_CLR, 1, NULL)) {
                ops_session_end();
                return 100;
            }
            osd_forget();
            if (!s_last_rom[0] || card_launch_core_id() != (int)(st >> 24)) {
                exit_reason = " Cannot reload. No matching file was launched.";
                act = OSD_EXIT;
            } else if (!allow_reload(esp_timer_get_time())) {
                exit_reason = " Automatic reload stopped after 3 attempts in 60 seconds.";
                act = OSD_EXIT;
            } else {
                printf("menu: automatic reload %u in 60s, %s\n", reload_count, s_last_rom);
                act = OSD_RESET;
            }
            if (act == OSD_EXIT) printf("menu:%s\n", exit_reason);
        } else if (live_flags & (2|4|8|16)) {
            // Reattach to an interrupted controller request.
            act=OSD_EXIT;
        } else if (osd_is_open()) {
            act = osd_service(hotkey);
            next = 50;
        } else if (hotkey) { /* the platform hotkey: in-game menu, or straight back for cores without one */
            shell_cmd(SH_FLAGS_CLR, 1, NULL);
            bool own_rom = have_st && card_launch_core_id() == (int)((st >> 24) & 0xFF);
            const char *rn = own_rom ? strrchr(s_last_rom, '/') : "/"; /* no stale game name over a core started without one */
            char title[24];
            core_title(running_core(), title, sizeof title);
            if (osd_present() && osd_open(title, rn ? rn + 1 : own_rom ? s_last_rom : "")) {
                int64_t elapsed = esp_timer_get_time() - t2;
                portENTER_CRITICAL(&s_ui_lock);
                s_osd_open_us = elapsed;
                portEXIT_CRITICAL(&s_ui_lock);
                next = 50;
            } else act = OSD_EXIT;
        }
        // Only the directly launched DOS session may return via OUT E0h.
        if (dos_direct && dos_generation!=ops_generation()) dos_direct=false;
        if (dos_direct && have_st && (st>>24)==5 && service && act==OSD_NONE && !osd_is_open()) {
            uint32_t lo;
            if (shell_cmd(SH_INFO_LO,0,&lo) && ((lo>>8)&0xffff)==0xd091) act=OSD_EXIT;
        }
        // After hotkeys, before save processing. No independent JTAG task.
        // B14 bit 6 follows CMD24 BUSY even during ordinary file writes.
        // Keep NAPT alive through that flag alone. Preserve every shutdown gate.
        const bool bridge_live = (live_flags & ~0x40)==1;
        if (bridge_live && !lease_checking() && !osd_sd_active() &&
            !osd_is_open() && act==OSD_NONE && !(st & SH_RESP_MENU)) {
            if (tl_bridge_poll(false)) next=fast55?0:10;
            // A completed direct app uses the same SD save path as F12 Exit.
            if (tl_launch_finished() && lease_active()) act=OSD_EXIT;
        } else if (!lease_checking() && ((live_flags & ~0x60)==3 ||
                   (live_flags & ~0x40)==9 || (bridge_live && osd_sd_active()))) {
            if(tl_bridge_poll(true)) next=fast55?0:10;
        } else if (bridge_live && !lease_checking() &&
                   (act==OSD_EXIT || act==OSD_RESET || act==OSD_SAVE_EXIT)) {
            // Preserve any pending USB reply until the freeze starts.
            next=10;
        } else if (act!=OSD_NONE || !bridge_live || lease_checking() || osd_sd_active()) {
            tl_bridge_stop();
        }
        bool checked=lease_checking();
        act=osd_sd_tick(act);
        if(checked && act==OSD_RESET && (!s_last_rom[0] ||
           strcasecmp(s_last_rom,TL_NORMAL) ||
           (lease_dirty() && !lease_next_check())))act=OSD_EXIT;
        if (act == OSD_WORK) { /* save-state card work, outside this session */
            ops_session_end();
            if (save_due) save_flush();
            osd_work(s_last_rom);
            return 20;
        }
        if (act == OSD_EXIT || act == OSD_SAVE_EXIT) {
            s_return = (struct return_sample){.start = esp_timer_get_time()};
            bool due = save_final(act == OSD_SAVE_EXIT); /* with an automatic state the game stays paused */
            ops_session_end();
            if (due) save_flush(); /* while the game core (and its card writer) is still there */
            s_return.battery = esp_timer_get_time();
            if (act == OSD_SAVE_EXIT) { /* the game is still paused: keep where we are */
                char m2[160];
                if (!state_save(s_last_rom, STATE_AUTO, m2, sizeof m2)) {
                    printf("menu: save & exit failed: %s\n", m2);
                    osd_save_exit_failed();
                    return 50;
                }
            }
            card_zip_forget();
            s_return.state = esp_timer_get_time();
            int id = lease_forcing()?0:find_core("menu");
            s_return.lookup = esp_timer_get_time();
            char m2[120];
            if (id >= 0 && (lease_forcing() ? ops_force_menu(id,m2,sizeof m2) :
                            ops_load(id,false,m2,sizeof m2))) {
                s_return.loaded = esp_timer_get_time();
                s_return.spi_khz = jtag_get_spi_khz();
                printf("menu: back to the menu (core %d)\n", id);
                snprintf(s_msg, sizeof s_msg, "%s", exit_reason);
                return 0;
            } else
                printf("menu: no stored core with 'menu' in its name could be loaded\n");
            return 100;
        }
        if (act == OSD_CLEARHS) {
            /* Clear high scores: launched again as Reset game, with the core's
             * blank streamed into its save; the game boots, finds it blank and
             * writes its own default table, which the normal saving keeps */
            ops_session_end();
            card_arcade_clear_next();
            char m2[160];
            bool ok = s_last_rom[0] && card_launch(s_last_rom, 0x1, m2, sizeof m2);
            printf("menu: clear high scores: %s\n", ok ? m2 : s_last_rom[0] ? m2 : "no game to launch again");
            if (ok) save_clear();
            else reset_failed(m2);
            return 100;
        }
        if (act == OSD_RESET && !s_last_rom[0] && have_st && card_launch_core_id() == (int)((st >> 24) & 0xFF) &&
            card_launch_sysdesc(NULL) > 0) {
            /* a core with system ROMs started with no file (CoCo BASIC): launched again the same way,
             * ROMs included - a bare core reset would leave it without them */
            ops_session_end();
            char m2[160];
            bool ok = card_launch("", 0x1, m2, sizeof m2);
            printf("menu: reset: %s\n", ok ? m2 : "the core did not start again");
            if (!ok) reset_failed(m2);
            return 100;
        }
        if (act == OSD_RESET) {
            /* a core started without a file (DOSPGA), or one loaded directly (menu or web page) after a game:
             * reset it, as its own reset button would, instead of streaming an older game's ROM into it */
            bool fileless = !s_last_rom[0] || !have_st || card_launch_core_id() != (int)((st >> 24) & 0xFF);
            if (fileless) {
                shell_cmd(SH_CORE_CTRL, 0x1, NULL);
                vTaskDelay(pdMS_TO_TICKS(20));
                shell_cmd(SH_CORE_CTRL, 0x0, NULL);
                ops_session_end();
                printf("menu: reset: core reset (no file)\n");
                return 100;
            }
            bool due = save_final(false);
            ops_session_end();
            if (due) save_flush();
            char m2[160];
            bool ok = card_launch(s_last_rom, 0x1, m2, sizeof m2);
            printf("menu: reset game: %s\n", ok ? m2 : "the ROM did not reload");
            if (!ok) reset_failed(m2);
            return 100;
        }
    } else {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        new_game = true;
        if (!s_active) {
            s_home_started = esp_timer_get_time();
            portENTER_CRITICAL(&s_ui_lock);
            s_bg_ready_us = -1;
            s_ui[0] = (struct ui_sample){0};
            portEXIT_CRITICAL(&s_ui_lock);
            s_active = true;
            s_activity = esp_timer_get_time();
            s_saver_bg = -1;
            s_saver = s_wake_release = false;
            /* The card may have been inserted, removed or replaced while
             * the menu was away. Neither a successful nor a failed old
             * scan describes this session. Refresh once, not every poll. */
            s_lib_tried = false;
            s_cont.force = true;
            bg_forget();
            if (lease_last_code()==255) snprintf(s_msg,sizeof s_msg," Check interrupted. Open /linux-check");
            else if (lease_last_code()>=0 && !lease_next_check()) snprintf(s_msg,sizeof s_msg," Linux check %d. Open /linux-check",lease_last_code());
            else if (lease_dirty()) snprintf(s_msg,sizeof s_msg," Linux unsaved. Check required before writing.");
            else if (!s_msg[0] || !strcmp(s_msg, s_lib_note))
                snprintf(s_msg, sizeof s_msg, " Reading the library ...");
            s_btn.init = false;
            /* pictures and box art off: the core may still show them from
             * before (an S3 restart leaves the menu core running) */
            gfx_slots_off();
            if (s_br.open || s_br.page >= 0) {
                s_br.open = false;
                s_br.page = -1;
                home_show(-3);
            }
            s_pick.open = false;
            s_ch.open = false;
            s_art_hide_pending = false;
            s_art.on = false; /* a fresh menu core: art off */
            /* Cover the initial card scan without delaying the first screen
             * for artwork. No assumption that the game preserved SDRAM. */
            s_bg_retry = 0;
            s_bg_shown = s_mode == M_HOME && bg_show(BG_LOADING, s_bg_dim) ? BG_LOADING : -2;
            s_ent_shown = -2, s_logo_on = s_title_on = false;
            uint8_t tp[64] = {0};
            for (int i = 0; i < 16; i++) memcpy(tp + i * 4, s_tpal[i], 3);
            shell_stream_to_core(TEXT_PAL, tp, sizeof tp);
            s_art.shown = -1;
            usb_core_changed();
            s_noctl = false, s_noctl_t = 0; /* USB starts over: the grace time again */
            s_cont.known = false; /* a game may have left a new automatic state */
            if (s_restart) {
                s_restart = false;
                home_reset();
            } else if (s_mode == M_HOME) left_make(); /* cores may have changed while away */
            shell_cmd(SH_CORE_CTRL, s_fine ? 2 : 0, NULL);
            render();
            screen_resend();
            flush(); /* Show the menu before USB enumeration; dirty rows retry below. */
        }
        static char last_ip[32];
        char ip[32];
        ip_str(ip, sizeof ip);
        if (strcmp(ip, last_ip)) {
            snprintf(last_ip, sizeof last_ip, "%s", ip);
            render();
        }
        /* cores stored, deleted or reordered from the web: refresh the list
         * if it is on screen, keeping the selection on the same line */
        static uint32_t seen_gen;
        uint32_t gen = storage_gen();
        if (gen != seen_gen && s_mode == M_HOME && !s_br.open && !pads_is_open()) {
            seen_gen = gen;
            left_make(); /* the same entry stays highlighted */
            render();
        }
        uint32_t board_buttons = (st >> 8) & 0xFFFF;
        if (!s_saver && !s_wake_release) buttons(board_buttons);
        /* USB: attach / enumerate / detach, then the pad word from core_info[31:16] */
        bool had_keyboard = usb_has_full_speed_keyboard();
        usb_state_t was = usb_info()->state;
        xSemaphoreGive(s_mx); /* enumeration can take a while; don't block the web */
        int64_t t3 = esp_timer_get_time();
        usb_service(play_pending);
        int64_t t4 = esp_timer_get_time();
        s_t_usb += t4 - t3;
        uint32_t hi = 0;
        uint8_t pr[6] = {0};
        ui_sample(false, false);
        bool pad_ok = shell_cmd(SH_INFO_HI, 0, &hi) && usb_info()->state == USB_ST_READY && shell_creg_read(0x024, pr, 6);
        xSemaphoreTake(s_mx, portMAX_DELAY);
        bool noctl = s_noctl;
        if (usb_has_control()) s_noctl_t = 0, s_noctl = false;
        else if (!s_noctl_t) s_noctl_t = t4;
        else if (t4 - s_noctl_t >= NOCTL_US) s_noctl = true;
        if (noctl != s_noctl) printf("menu: %s\n", s_noctl ? "no USB gamepad or keyboard detected: banner shown" : "a USB gamepad or keyboard is set up: banner gone");
        bool keyboard = usb_has_full_speed_keyboard();
        if (keyboard && !strcmp(s_msg, " " LINUX_KEYBOARD_MSG)) s_msg[0] = 0;
        if (usb_info()->state != was || noctl != s_noctl || keyboard != had_keyboard) render();
        int64_t t5 = esp_timer_get_time();
        s_t_pad += t5 - t4;
        int64_t now = esp_timer_get_time();
        uint16_t held = pad_ok ? (uint16_t)(hi >> 8) : 0;
        bool input = held || pr[0] || pr[1] || (board_buttons & 0x300) ||
                     (s_btn.init && ((board_buttons & 15) != s_btn.s1_count || ((board_buttons >> 4) & 15) != s_btn.s2_count));
        if (setup_prompt.step && now >= setup_prompt.expires) {
            setup_prompt.step = 0;
            snprintf(s_msg, sizeof s_msg, " Linux setup timed out");
            render();
        }
        if (input) s_activity = now;
        if (s_saver && input) {
            s_saver = false;
            s_wake_release = true;
            render();
        }
        if (s_wake_release) {
            s_btn.init = false;
            buttons(board_buttons); /* baseline, including a tap between polls */
            s_pad_prev = held;
            if (!held && !(board_buttons & 0x300)) s_wake_release = false;
        } else if (s_saver) {
            int step = (int)(now / 2000000);
            if (step != s_saver_step) { s_saver_step = step; render(); }
        } else if (pads_is_open()) {
            uint16_t keys = s_pads_keys;
            s_pads_keys = 0;
            if (pads_service(pad_ok ? (uint16_t)(hi >> 8) : 0, (pad_ok ? pr[0] | pr[1] << 8 : 0) | keys, now) || !pads_is_open())
                render();
            s_pad_prev = 0xFFFF; /* back in the list: only new presses */
        } else if (pad_ok) usb_pad_keys((uint16_t)(hi >> 8), pr);
        if (!s_saver && s_saver_bg >= 0 && bg_show(s_saver_bg, s_bg_dim)) {
            s_bg_shown = s_saver_bg;
            s_saver_bg = -1;
        }
        if (!s_saver && s_saver_delay && !s_br.open && !s_fl.open && !chooser_open() &&
            !pads_is_open() && !s_bg_preview[0] &&
            now - s_activity >= (int64_t)saver_minutes[s_saver_delay] * 60000000 &&
            gfx_slots_off() && bg_show(-1, s_bg_dim)) {
            s_saver_bg = s_bg_shown;
            s_art.on = false; s_art.shown = -1;
            s_bg_shown = s_ent_shown = -2;
            s_logo_on = s_title_on = false;
            s_saver = true;
            render();
        }
        if (s_art_hide_pending) { /* already attached to the menu, before the new selection is drawn */
            rominfo_art_off();
            s_art_hide_pending = false;
        }
        bool drawn = !s_dirty || flush();
        if (!drawn) printf("menu: screen write failed\n");
        if (setup_prompt.step)
            setup_screen_poll(drawn, pad_ok && !input && !uxQueueMessagesWaiting(s_keys));
        s_t_flush += esp_timer_get_time() - t5;
        xSemaphoreGive(s_mx);
    }
    int64_t t6 = esp_timer_get_time();
    ops_session_end();
    if (save_due) save_flush();
    int64_t t7 = esp_timer_get_time();
    s_t_end += t7 - t6;
    s_t_total += t7 - t0;
    s_t_n++;
    return next;
}

const char *menu_last_rom(void) { return s_last_rom; }

void menu_timing(char *out, size_t n)
{
    uint32_t k = s_t_n ? s_t_n : 1;
    snprintf(out, n,
             "%lu polls, average ms: session start %.1f, shell check %.1f, usb %.1f, pad read %.1f, redraw %.1f, "
             "session end %.1f, total %.1f",
             (unsigned long)s_t_n, s_t_sess / 1e3 / k, s_t_id / 1e3 / k, s_t_usb / 1e3 / k, s_t_pad / 1e3 / k,
             s_t_flush / 1e3 / k, s_t_end / 1e3 / k, s_t_total / 1e3 / k);
    s_t_sess = s_t_id = s_t_usb = s_t_pad = s_t_flush = s_t_end = s_t_total = 0;
    s_t_n = 0;
}

static void task(void *arg)
{
    for (;;) {
        bool contended = false;
        startup.stage = "session";
        startup.polls++;
        int wait = poll(&contended);
        startup.completed++;
        if(!wait)taskYIELD();
        if (!lease_attachable()) tl_bridge_stop();
        lease_end_turn();
        if (!contended && s_bg_more) wait = 1; /* a background picture loading: the next chunk soon (keys still come first) */
        int k;
        bool acted = false, woke = false;
        while (xQueuePeek(s_keys, &k, acted ? 0 : pdMS_TO_TICKS(wait)) == pdTRUE) {
            if (contended && (k == MENU_KEY_SELECT || k == MENU_KEY_RIGHT)) break;
            if (xQueueReceive(s_keys, &k, 0) != pdTRUE) break;
            if (k == MENU_WAKE_PLAY) break;
            xSemaphoreTake(s_mx, portMAX_DELAY);
            if (s_active) {
                s_activity = esp_timer_get_time();
                if (s_saver) { s_saver = false; woke = true; render(); }
                else if (!woke && !s_wake_release) {
                    local_input=k>0;
                    act(local_input?k:-k);
                    local_input=false;
                }
            }
            xSemaphoreGive(s_mx);
            acted = true;
        }
        if (contended || s_play_pending) continue; /* retry input before optional card work */
        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (s_saver) { xSemaphoreGive(s_mx); continue; }
        br_service();
        info_service();
        arcade_service();
        lib_service();
        cont_service();
        art_service();
        bg_service();
        xSemaphoreGive(s_mx);
    }
}

/* ------------------------------------------------------------------ API */
void menu_init(void)
{
    s_scr = heap_caps_calloc(1, SCREEN_BYTES, MALLOC_CAP_SPIRAM);
    s_sent = heap_caps_calloc(1, SCREEN_BYTES, MALLOC_CAP_SPIRAM);
    startup.stage = "menu_alloc";
    s_items = heap_caps_calloc(ITEMS_MAX, sizeof(item_t), MALLOC_CAP_SPIRAM);
    s_ri = heap_caps_calloc(RI_MAX, sizeof(rom_info_t), MALLOC_CAP_SPIRAM);
    s_keys = xQueueCreate(32, sizeof(int));
    s_mx = xSemaphoreCreateMutex();
    s_shots = xQueueCreate(1, sizeof(shot_request_t *));
    s_shot_done = xSemaphoreCreateBinary();
    s_req_done = xSemaphoreCreateBinary();
    s_req_one = xSemaphoreCreateMutex();
    if (!s_scr || !s_sent || !s_items || !s_ri || !s_keys || !s_mx || !s_shots ||
        !s_shot_done || !s_req_done || !s_req_one) {
        startup.stage = "menu_alloc_failed";
        return;
    }
    nvs_handle_t h;
    if (nvs_open("tl", NVS_READONLY, &h) == ESP_OK) {
        uint8_t f = 0;
        if (nvs_get_u8(h, "saver_delay", &f) == ESP_OK && f < sizeof saver_minutes) s_saver_delay = f;
        if (nvs_get_u8(h, "menu_fine", &f) == ESP_OK) s_fine = f;
        nvs_close(h);
    }
    left_make();
    render();
    const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    startup.free_before_menu = heap_caps_get_free_size(caps);
    startup.largest_before_menu = heap_caps_get_largest_free_block(caps);
    startup.stage = "creating";
    if (xTaskCreate(task, "menu", 8192, NULL, 4, NULL) != pdPASS) {
        startup.stage = "task_create_failed";
        return;
    }
    startup.menu_created = true;
}

void menu_key(int k) {
    // Web/serial navigation may not confirm a destructive setup.
    if(k>=MENU_KEY_UP && k<=MENU_KEY_NEXT) xQueueSend(s_keys, &(int){-k}, 0);
}

void menu_set_enabled(bool on) { s_enabled = on; }
bool menu_enabled(void) { return s_enabled; }
bool menu_active(void) { return s_active; }

void menu_set_fine(bool fine)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    set_fine_locked(fine);
    render();
    xSemaphoreGive(s_mx);
}
bool menu_fine(void) { return s_fine; }

int menu_screen_text(char *out, size_t n)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    size_t o = 0;
    for (int r = 0; r < rows() && o + cols() + 2 < n; r++) {
        for (int c = 0; c < cols(); c++) {
            unsigned char ch = s_scr[r][c * 2];
            out[o++] = ch >= 32 && ch < 127 ? (char)ch : ' ';
        }
        out[o++] = '\n';
    }
    for (int k = 0; k < RG_N; k++) { /* the text regions: size, place, text */
        const rg_t *g = &s_rg[k];
        if (!g->on) continue;
        int w = (g->x1 - g->x0) / ts_w[g->size], h = (g->y1 - g->y0) / ts_h[g->size];
        if (o + 64 < n) o += snprintf(out + o, n - o, "region %d: %dx%d at (%d,%d), %dx%d cells\n", k, ts_w[g->size],
                                      ts_h[g->size], g->x0, g->y0, w, h);
        for (int r = g->row; r < g->row + h && r < ROWS_MAX && o + w + 4 < n; r++) {
            out[o++] = ' ', out[o++] = ' ';
            for (int c = 0; c < w; c++) {
                unsigned char ch = s_scr[r][c * 2];
                out[o++] = ch >= 32 && ch < 127 ? (char)ch : ' ';
            }
            out[o++] = '\n';
        }
    }
    out[o] = 0;
    xSemaphoreGive(s_mx);
    return (int)o;
}

int menu_selected(char *name, size_t n)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    int k = s_n ? s_sel : -1;
    if (name) snprintf(name, n, "%s", k >= 0 ? s_items[k].name : "");
    if (s_mode == M_HOME) {
        k = s_focus_r ? s_rsel : s_lsel;
        char t[120] = "";
        if (name) snprintf(name, n, "%s", home_sel_name(t, sizeof t));
    }
    if (s_pick.open) {
        if (name) pick_label(s_pick.slot, name, n);
        k = s_pick.slot + 1;
    }
    if (s_ch.open && name) { /* the "Open with" list: its entry */
        core_header_t h;
        if (!storage_header(s_ch.ids[s_ch.sel], &h)) h.name[0] = 0;
        snprintf(name, n, "Core %d: %s", s_ch.ids[s_ch.sel], h.name);
        k = s_ch.sel;
    }
    xSemaphoreGive(s_mx);
    return k;
}

void menu_art_last(char *out, size_t n)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    snprintf(out, n, "%s%s", s_art.last, s_art.on ? " (shown)" : "");
    xSemaphoreGive(s_mx);
}
