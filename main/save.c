/* Battery saves: see save.h and docs/SAVES.md. Runs on the menu task. */
#include "save.h"

/* Status strings are cut to fit on purpose. */
#pragma GCC diagnostic ignored "-Wformat-truncation"

#include <stdio.h>
#include <string.h>

#include "cardfs.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "ops.h"
#include "osd.h"
#include "shell.h"
#include "state.h"

#define QUIET_US 3000000LL     /* the game stopped writing its save RAM this long ago */
#define MIN_GAP_US 60000000LL  /* auto-saves at most this often */

static bool s_on, s_pending, s_due, s_cnt_ok, s_req, s_arcade, s_failed;
static uint32_t s_gen;
static char s_rom[260];
static uint8_t *s_saved, *s_cur; /* SAVE_MAX each, PSRAM */
static int s_board, s_size;
static uint16_t s_cnt;
static int64_t s_t_change, s_t_write;
static int s_writes, s_fails;
static char s_last[200];

void save_paths(const char *rom, char *dir, size_t dn, char *file, size_t fn)
{
    const char *sl = strrchr(rom, '/');
    int dl = sl ? (int)(sl - rom) : 0;
    const char *name = sl ? sl + 1 : rom;
    const char *dot = strrchr(name, '.');
    int nl = dot ? (int)(dot - name) : (int)strlen(name);
    snprintf(dir, dn, "%.*s/SAVES", dl, rom);
    snprintf(file, fn, "%.*s/SAVES/%.*s.SAV", dl, rom, nl, name);
}

int save_bytes(int board) { return board == SAVE_32K ? SAVE_MAX : SAVE_SIZE; }
int save_board(void) { return s_on ? s_board : SAVE_PLAIN; }

void save_launch(const char *rom, bool battery, int board, const uint8_t *data)
{
    if (battery && !s_saved) {
        s_saved = heap_caps_malloc(SAVE_MAX, MALLOC_CAP_SPIRAM);
        s_cur = heap_caps_malloc(SAVE_MAX, MALLOC_CAP_SPIRAM);
        if (!s_saved || !s_cur) {
            printf("save: no memory for the save buffers\n");
            battery = false;
        }
    }
    /* The same game launched again (Reset game) after its last write failed:
     * the failure stays (said in the menu) and the game's memory is compared
     * with the file at the next poll, as a change just made, so the write is
     * tried again. Reset itself does not make the save good. */
    bool again = battery && s_on && s_failed && !strcmp(rom, s_rom);
    int fails = s_fails, writes = s_writes;
    s_on = battery;
    s_arcade = false;
    s_board = battery ? board : SAVE_PLAIN;
    s_size = save_bytes(s_board);
    s_gen = ops_generation();
    s_pending = s_due = s_cnt_ok = s_req = s_failed = false;
    s_t_write = 0;
    s_writes = s_fails = 0;
    if (again) {
        s_failed = s_pending = true;
        s_t_change = esp_timer_get_time() - QUIET_US;
        s_fails = fails, s_writes = writes;
    } else
        s_last[0] = 0;
    snprintf(s_rom, sizeof s_rom, "%s", rom);
    if (battery && data) memcpy(s_saved, data, s_size);
}

void save_launch_arcade(const char *rom, const uint8_t *data, int n)
{
    if (n <= 0 || n > SAVE_SIZE) {
        save_launch(rom, false, SAVE_PLAIN, NULL);
        return;
    }
    save_launch(rom, true, SAVE_PLAIN, NULL); /* the buffers; then the arcade size */
    if (!s_on) return;
    s_arcade = true;
    s_size = n;
    memcpy(s_saved, data, n);
}

static bool active(void)
{
    if (s_on && ops_generation() != s_gen) s_on = false; /* the core was reloaded */
    return s_on;
}

/* Snapshot the mirror (and for 32 KB boards the rest, from SDRAM: the game
 * holds for that moment); due if it differs from the last file contents.
 * paused: the game is already paused (in-game menu open). */
static bool check(bool paused)
{
    if (!shell_creg_block_read(0x8000, s_cur, s_size < SAVE_SIZE ? s_size : SAVE_SIZE) ||
        (s_size > SAVE_SIZE && !state_read_sdram(0x3C0000 + SAVE_SIZE, s_cur + SAVE_SIZE, s_size - SAVE_SIZE, paused))) {
        printf("save: reading the save RAM failed\n");
        return false;
    }
    s_due = memcmp(s_cur, s_saved, s_size) != 0;
    return s_due;
}

bool save_poll(void)
{
    if (!active()) return false;
    if (s_due) return true;
    uint8_t c[2];
    if (!shell_creg_read(0xA01, c, 2)) return false;
    uint16_t cnt = c[0] | c[1] << 8;
    int64_t now = esp_timer_get_time();
    if (!s_cnt_ok) {
        s_cnt = cnt;
        s_cnt_ok = true;
    } else if (cnt != s_cnt) {
        s_cnt = cnt;
        s_pending = true;
        s_t_change = now;
    }
    if (s_req) {
        s_req = false;
        s_pending = false;
        if (!check(osd_is_open())) snprintf(s_last, sizeof s_last, "nothing to save (unchanged)");
        return s_due;
    }
    /* 32 KB boards: no auto-save (reading the upper 24 KB holds the game ~0.6 s);
     * saved on Exit / Reset, or on request (console `save now`) */
    /* an arcade save (64 bytes, changed only when a high score goes in): no once-a-minute limit */
    if (s_pending && s_size <= SAVE_SIZE && now - s_t_change >= QUIET_US &&
        (s_arcade || !s_t_write || now - s_t_write >= MIN_GAP_US)) {
        s_pending = false;
        return check(osd_is_open());
    }
    return false;
}

bool save_final(bool paused)
{
    if (!active()) return false;
    return s_due || check(paused);
}

void save_flush(void)
{
    if (!s_due) return;
    s_due = false;
    char msg[150];
    int64_t t0 = esp_timer_get_time();
    bool ok = card_save_write(s_rom, s_cur, s_size, msg, sizeof msg);
    s_t_write = esp_timer_get_time();
    s_failed = !ok;
    if (ok) {
        memcpy(s_saved, s_cur, s_size);
        s_writes++;
    } else {
        s_fails++;
        s_pending = true; /* try again after the gap */
        s_t_change = s_t_write;
    }
    snprintf(s_last, sizeof s_last, "%s (%lld ms)", msg, (s_t_write - t0) / 1000);
    printf("save: %s\n", s_last);
}

void save_request(void) { s_req = true; }

bool save_is_arcade(void) { return active() && s_arcade; }
bool save_unsaved(void) { return active() && s_failed; }

void save_clear(void)
{
    if (!active() || !s_arcade) return;
    memset(s_cur, 0xFF, s_size); /* the chip's blank, as the core streamed it */
    s_due = true;                /* written even if the file is already blank */
    s_pending = false;
    save_flush();
}

void save_before_replace(void)
{
    if (!active()) return;
    char m[120];
    if (!ops_session_begin(m, sizeof m)) {
        printf("save: before the core change: %s\n", m);
        return;
    }
    shell_reset_state();
    bool due = save_final(osd_is_open());
    ops_session_end();
    if (due) save_flush();
}

bool save_check_sdram(char *msg, size_t n)
{
    if (!active()) {
        snprintf(msg, n, "no battery save in the running game");
        return false;
    }
    uint8_t *a = heap_caps_malloc(SAVE_SIZE, MALLOC_CAP_SPIRAM), *b = heap_caps_malloc(SAVE_SIZE, MALLOC_CAP_SPIRAM);
    bool ok = a && b && ops_session_begin(msg, n);
    if (ok) {
        shell_reset_state();
        bool paused = osd_is_open();
        ok = shell_creg_block_read(0x8000, a, SAVE_SIZE) && state_read_sdram(0x3C0000, b, SAVE_SIZE, paused);
        ops_session_end();
        if (!ok) snprintf(msg, n, "reading failed");
        else {
            int diff = 0;
            for (int i = 0; i < SAVE_SIZE; i++) diff += a[i] != b[i];
            ok = diff == 0;
            snprintf(msg, n, "mirror vs SDRAM (first 8 KB): %s (%d bytes differ)", ok ? "MATCH" : "DIFFER", diff);
        }
    } else if (!a || !b) snprintf(msg, n, "no memory");
    heap_caps_free(a);
    heap_caps_free(b);
    return ok;
}

void save_status(char *out, size_t n)
{
    if (!active())
        snprintf(out, n, "no battery save in the running game%s%s", s_last[0] ? "; last: " : "", s_last);
    else if (s_arcade)
        snprintf(out, n, "%s: arcade save on (%d bytes), %d written, %d failed%s%s%s", s_rom, s_size, s_writes, s_fails,
                 s_pending ? ", change pending" : "", s_last[0] ? "; last: " : "", s_last);
    else
        snprintf(out, n, "%s: battery save on (%d KB%s), %d written, %d failed%s%s%s", s_rom, s_size / 1024,
                 s_board == SAVE_SOROM ? ", SOROM" : "", s_writes, s_fails,
                 s_pending ? ", change pending" : "", s_last[0] ? "; last: " : "", s_last);
}
