#include "startup.h"
#include "lease.h"
#include "linux_upgrade.h"
#include "journal.h"
/* tangLoader firmware: Tang Nano 20K core manager on an ESP32-S3 (was ESP32-C3).
 *
 * The JTAG lines are shared with the Nano 20K's BL616. In standalone use the
 * BL616 runs bl616/release_jtag and leaves them floating; with the Nano on PC
 * USB the BL616 drives them, so every JTAG operation re-probes first (ops.c).
 *
 * Web UI: http://tangloader.local/ (web.c). Console over the S3's USB
 * Serial/JTAG:
 *   wifi [<ssid> <password>]     show status / set credentials
 *   cores                        list stored cores
 *   load <id>                    run a core from FPGA SRAM
 *   flash id|verify <id>|write <id> [tail]|backup [id]   FPGA SPI flash
 *   reload                       FPGA reconfigures from its SPI flash
 *   delete <id>                  remove a stored core
 *   probe | idcode | status | speed [n] | release
 *   shell [clear]                running core's tangLoader shell (docs/SHELL.md)
 *   sd [read <lba> | stream <lba> <n> | div <n> | uspeed <ns>]   SD card via the shell
 *   ls [path]                    directory on the card (0: first FAT partition, 1: partition 2)
 *   usb [report|map [slot]|log|retry]   USB input (set-up by the S3, polled by the fabric)
 *   volume [0-31]                master volume: 0 mute, 24 unity, 2 dB steps (docs/AUDIO.md)
 *   save [now|test]              battery save status; now = check and write on the next poll;
 *                                test = card write self-test (docs/SAVES.md)
 *   menu [on|off|fine|large|up|down|left|right|select|back]   on-screen menu (menu core); no arg prints the screen
 * Append 'force' to skip the JTAG probe gate (only if you know the bus is free).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cardfs.h"
#include "esp_console.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "gowin.h"
#include "jtag.h"
#include "bg.h"
#include "menu.h"
#include "net.h"
#include "nvs_flash.h"
#include "ops.h"
#include "link.h"
#include "sd.h"
#include "shell.h"
#include "storage.h"
#include "usb.h"
#include "volume.h"
#include "save.h"
#include "state.h"
#include "osd.h"
#include "web.h"


static bool has_force(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "force") == 0) return true;
    return false;
}

static bool arg_id(int argc, char **argv, int idx, int *id)
{
    if (argc <= idx || strcmp(argv[idx], "force") == 0) return false;
    char *end;
    long v = strtol(argv[idx], &end, 10);
    if (*end || v < 0 || v > CORE_ID_MAX) return false;
    *id = (int)v;
    return true;
}

static void report(bool ok, const char *msg) { printf("%s%s\n", ok ? "" : "FAILED: ", msg); }

static int cmd_link(int argc, char **argv)
{
    if (argc > 1) {
        link_mode_t m;
        if (!link_mode_parse(argv[1], &m)) {
            printf("usage: jtagmode [auto | direct | usb]\n");
            return 1;
        }
        printf(link_set_mode(m) ? "JTAG path mode %s saved; applies after a restart\n" : "could not save %s\n", argv[1]);
        return 0;
    }
    link_status_t st;
    link_status(&st);
    printf("JTAG path: %s (mode %s, saved %s)\n  %s\n  %s\nevents:\n%s", st.active, link_mode_name(st.mode),
           link_mode_name(link_mode()), st.state, st.reason, link_events());
    return 0;
}

static int cmd_probe(int argc, char **argv)
{
    ops_probe(true);
    return 0;
}

static int cmd_idcode(int argc, char **argv)
{
    uint32_t id = 0;
    if (!ops_idcode(has_force(argc, argv), &id)) return 1;
    printf("IDCODE 0x%08lX %s\n", (unsigned long)id,
           id == GW2AR18_IDCODE ? "= GW2AR-18C, JTAG link OK"
           : id == 0xFFFFFFFF   ? "(all ones: TDO not driven - wiring/GND?)"
           : id == 0            ? "(all zeros: TDO stuck low?)"
                                : "(unexpected)");
    return 0;
}

static int cmd_status(int argc, char **argv)
{
    ops_state_t st = {0};
    if (!ops_status(has_force(argc, argv), &st)) return 1;
    gw_print_status(st.status);
    printf("usercode 0x%08lX; boot default written by tangLoader: core %d (crc 0x%08lX)\n",
           (unsigned long)st.usercode, st.flash_core, (unsigned long)st.flash_crc);
    return 0;
}

static void list_cb(int id, const core_header_t *h, void *ctx)
{
    printf("%2d  %-28s %7lu bytes (%s %lu)  usercode 0x%08lX  %s\n", id, h->name,
           (unsigned long)h->data_len, h->comp_format ? "deflate" : "stored",
           (unsigned long)h->comp_len, (unsigned long)h->usercode, h->created);
    (*(int *)ctx)++;
}

static int cmd_cores(int argc, char **argv)
{
    int n = 0;
    storage_list(list_cb, &n);
    size_t total, used;
    storage_usage(&total, &used);
    printf("%d core(s); storage %u of %u KB used\n", n, (unsigned)(used / 1024), (unsigned)(total / 1024));
    return 0;
}

static int cmd_load(int argc, char **argv)
{
    int id;
    if (!arg_id(argc, argv, 1, &id)) {
        printf("usage: load <id> [force]\n");
        return 1;
    }
    char msg[160];
    save_before_replace(); /* the running game's save first, as Exit does */
    bool ok = ops_load(id, has_force(argc, argv), msg, sizeof msg);
    report(ok, msg);
    return ok ? 0 : 1;
}

static int cmd_delete(int argc, char **argv)
{
    int id;
    if (!arg_id(argc, argv, 1, &id)) {
        printf("usage: delete <id>\n");
        return 1;
    }
    bool ok = storage_delete(id);
    printf(ok ? "core %d deleted\n" : "no core %d\n", id);
    return ok ? 0 : 1;
}

static int cmd_flash(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "";
    bool force = has_force(argc, argv), tail = false;
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "tail") == 0) tail = true;
    char msg[160];
    int id;
    bool ok;
    if (!strcmp(sub, "id")) {
        ok = ops_flash_id(force, msg, sizeof msg);
        return ok ? 0 : 1;
    } else if (!strcmp(sub, "verify") && arg_id(argc, argv, 2, &id)) {
        ok = ops_flash_verify(id, force, msg, sizeof msg);
    } else if (!strcmp(sub, "write") && arg_id(argc, argv, 2, &id)) {
        ok = ops_flash_write(id, tail, force, msg, sizeof msg);
    } else if (!strcmp(sub, "backup")) {
        if (!arg_id(argc, argv, 2, &id)) id = -1;
        ok = ops_flash_backup(id, 907418, force, msg, sizeof msg) >= 0;
    } else {
        printf("usage: flash id | verify <id> | write <id> [tail] | backup [id]   (+ force)\n"
               "  each stops the running core (SRAM erase) and reloads it from flash after\n");
        return 1;
    }
    report(ok, msg);
    return ok ? 0 : 1;
}

static int cmd_reload(int argc, char **argv)
{
    char msg[120];
    bool ok = ops_reload(has_force(argc, argv), msg, sizeof msg);
    report(ok, msg);
    return ok ? 0 : 1;
}

static int cmd_erase(int argc, char **argv)
{
    char msg[120];
    bool ok = ops_erase(has_force(argc, argv), msg, sizeof msg);
    report(ok, msg);
    return ok ? 0 : 1;
}

static int cmd_ram(int argc, char **argv)
{
    const uint32_t caps[] = {MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT};
    for (int i = 0; i < 2; i++)
        printf("ram: %s free %u, minimum %u, largest block %u bytes\n", i ? "PSRAM" : "internal",
               (unsigned)heap_caps_get_free_size(caps[i]), (unsigned)heap_caps_get_minimum_free_size(caps[i]),
               (unsigned)heap_caps_get_largest_free_block(caps[i]));
    return 0;
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc == 3) {
        net_set_credentials(argv[1], argv[2]);
        printf("wifi: credentials saved, connecting to '%s'\n", argv[1]);
        return 0;
    }
    if (argc != 1) {
        printf("usage: wifi [<ssid> <password>]   (quote names with spaces)\n");
        return 1;
    }
    char s[200];
    net_describe(s, sizeof s);
    printf("wifi: %s\n", s);
    return 0;
}

static int cmd_speed(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "spi")) jtag_set_spi_khz(atoi(argv[2]));
    else if (argc > 1) jtag_set_fast_delay(atoi(argv[1]));
    printf("bitstream TCK: %s", jtag_get_spi_khz() ? "SPI " : "bit-bang");
    if (jtag_get_spi_khz()) printf("%d kHz", jtag_get_spi_khz());
    printf("; bit-bang delay %d (loop count per TCK phase; lower = faster)\n", jtag_get_fast_delay());
    return 0;
}

static int cmd_release(int argc, char **argv)
{
    if (ops_busy()) {
        printf("busy\n");
        return 1;
    }
    jtag_release();
    printf("released: TCK/TMS/TDI/TDO are inputs, no pulls\n");
    return 0;
}

static int cmd_shell(int argc, char **argv)
{
    char msg[160];
    bool ok;
    if (argc > 2 && strcmp(argv[1], "sync") == 0) {
        jtag_set_user_sync(strcmp(argv[2], "on") == 0);
        printf("user scans: GPIO write sync %s\n", jtag_get_user_sync() ? "ON" : "off");
        return 0;
    }
    if (argc > 2 && strcmp(argv[1], "drive") == 0) {
        jtag_set_drive(atoi(argv[2]));
        printf("JTAG drive strength %d (0..3)\n", jtag_get_drive());
        return 0;
    }
    if (argc > 2 && strcmp(argv[1], "irq") == 0) {
        jtag_set_user_noirq(strcmp(argv[2], "off") == 0);
        printf("user scans: interrupts %s per byte\n", jtag_get_user_noirq() ? "OFF" : "on");
        return 0;
    }
    if (argc > 2 && strcmp(argv[1], "stress") == 0) {
        char m2[240];
        ok = card_shell_stress(atoi(argv[2]), m2, sizeof m2);
        printf("%s\n", m2);
        return ok ? 0 : 1;
    }
    ok = (argc > 1 && strcmp(argv[1], "clear") == 0) ? card_menu_clear(msg, sizeof msg) : card_shell_status(msg, sizeof msg);
    printf("%s\n", msg);
    return ok ? 0 : 1;
}

static int cmd_sd(int argc, char **argv)
{
    char msg[240];
    bool ok;
    if (argc > 2 && strcmp(argv[1], "div") == 0) {
        sd_set_fast_div(atoi(argv[2]));
        printf("SD SPI divider override %s (SCK = core clock / (2 * (div + 1)); 0 = automatic, <= 20 MHz)\n", argv[2]);
        return 0;
    }
    if (argc > 2 && strcmp(argv[1], "uspeed") == 0) {
        shell_force_tck_ns((uint32_t)atoi(argv[2]));
        printf("user scan TCK phase forced to %s ns (0 = automatic from the core clock)\n", argv[2]);
        return 0;
    }
    if (argc > 2 && strcmp(argv[1], "read") == 0)
        ok = card_dump(strtoul(argv[2], NULL, 0), msg, sizeof msg);
    else if (argc > 3 && strcmp(argv[1], "stream") == 0)
        ok = card_stream_test(strtoul(argv[2], NULL, 0), strtoul(argv[3], NULL, 0), msg, sizeof msg);
    else
        ok = card_info(msg, sizeof msg);
    printf("%s\n", msg);
    return ok ? 0 : 1;
}

static void ls_print(const char *name, uint32_t size, bool dir, void *ctx)
{
    if (dir) printf("  %-10s  %s/\n", "<dir>", name);
    else printf("  %10lu  %s\n", (unsigned long)size, name);
}

static int cmd_ls(int argc, char **argv)
{
    char msg[160];
    bool ok = card_ls(argc > 1 ? argv[1] : "0:/", ls_print, NULL, msg, sizeof msg);
    printf("%s\n", msg);
    return ok ? 0 : 1;
}

static int cmd_menu(int argc, char **argv)
{
    enum { BUF_N = 128 * 37 + 2048 }; /* the grid, then the text regions */
    static char *buf; /* in PSRAM: internal RAM is full */
    if (!buf && !(buf = heap_caps_malloc(BUF_N, MALLOC_CAP_SPIRAM))) return 1;
    if (argc > 1) {
        const char *a = argv[1];
        if (!strcmp(a, "on")) menu_set_enabled(true);
        else if (!strcmp(a, "off")) menu_set_enabled(false);
        else if (!strcmp(a, "fine")) menu_set_fine(true);
        else if (!strcmp(a, "large")) menu_set_fine(false);
        else if (!strcmp(a, "up")) menu_key(MENU_KEY_UP);
        else if (!strcmp(a, "down")) menu_key(MENU_KEY_DOWN);
        else if (!strcmp(a, "select")) menu_key(MENU_KEY_SELECT);
        else if (!strcmp(a, "back")) menu_key(MENU_KEY_BACK);
        else if (!strcmp(a, "left")) menu_key(MENU_KEY_LEFT);
        else if (!strcmp(a, "right")) menu_key(MENU_KEY_RIGHT);
        else {
            printf("unknown: %s\n", a);
            return 1;
        }
        return 0;
    }
    menu_screen_text(buf, BUF_N);
    printf("%s", buf);
    uint32_t bad, fixed;
    shell_write_errors(&bad, &fixed);
    printf("shell buffer writes: %lu mismatches, %lu recovered by retry\n", (unsigned long)bad, (unsigned long)fixed);
    char tm[240];
    menu_timing(tm, sizeof tm);
    printf("%s\n", tm);
    printf("menu %s, %s, text %s\n", menu_enabled() ? "polling" : "off",
           menu_active() ? "menu core running" : "menu core not running", menu_fine() ? "1x 128x37" : "2x 64x18");
    return 0;
}

static int cmd_bg(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "dim")) menu_bg_dim(atoi(argv[2]));
    if (argc > 2 && !strcmp(argv[1], "preview")) menu_bg_preview(argv[2]);
    static char out[1200];
    bg_status(out, sizeof out);
    printf("%s", out);
    return 0;
}

static const char *pad_names[16] = {"up", "down", "left", "right", "A", "B", "X", "Y",
                                    "L", "R", "select", "start", "L2", "R2", "home", "spare"};

static int cmd_volume(int argc, char **argv)
{
    if (argc > 1) volume_set(atoi(argv[1]));
    int v = volume_get();
    if (v == 0) printf("volume 0 (mute)\n");
    else printf("volume %d (%+d dB)\n", v, (v - 24) * 2);
    return 0;
}

static int cmd_save(int argc, char **argv)
{
    char m[400];
    if (argc > 1 && !strcmp(argv[1], "test")) {
        bool ok = card_save_test(m, sizeof m);
        printf("%s%s\n", ok ? "" : "FAILED: ", m);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "sdram")) {
        bool ok = save_check_sdram(m, sizeof m);
        printf("%s%s\n", ok ? "" : "FAILED: ", m);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "now")) {
        save_request();
        printf("save: checking on the next poll\n");
        return 0;
    }
    save_status(m, sizeof m);
    printf("%s\n", m);
    return 0;
}

/* state [info|save N|load N]: save states of the running game (slot 0 = auto).
 * Pauses the game around the work (the in-game menu does the same). */
static int cmd_state(int argc, char **argv)
{
    const char *rom = menu_last_rom();
    char m[300];
    if (!rom[0]) {
        printf("no game launched from the menu\n");
        return 0;
    }
    if (argc < 2 || !strcmp(argv[1], "info")) {
        state_slot_t sl[STATE_SLOTS];
        if (!state_scan(rom, sl, m, sizeof m)) {
            printf("FAILED: %s\n", m);
            return 0;
        }
        for (int i = 0; i < STATE_SLOTS; i++) {
            char age[32] = "";
            state_age(sl[i].time, age, sizeof age);
            printf("%s: %s %s\n", i ? (char[]){'s', 'l', 'o', 't', ' ', (char)('0' + i), 0} : "auto  ",
                   sl[i].used ? "used" : "empty", age);
        }
        return 0;
    }
    if (argc < 3 || (strcmp(argv[1], "save") && strcmp(argv[1], "load") && strcmp(argv[1], "verify"))) {
        printf("state [info|save N|load N|verify N]\n");
        return 0;
    }
    int slot = atoi(argv[2]);
    if (slot < 0 || slot >= STATE_SLOTS) {
        printf("slot 0 (auto) .. 4\n");
        return 0;
    }
    if (!ops_session_begin(m, sizeof m)) {
        printf("FAILED: %s\n", m);
        return 0;
    }
    shell_reset_state();
    int sup = shell_present(NULL) ? state_support() : -1;
    bool paused = sup == 1 && shell_cmd(SH_CORE_CTRL, 2, NULL);
    ops_session_end();
    if (sup != 1) {
        printf("the running game has no save states (%d)\n", sup);
        return 0;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    bool ok;
    if (!strcmp(argv[1], "verify")) { /* load N, save to 4 with the game still held, compare */
        ok = state_load(rom, slot, m, sizeof m) && state_save(rom, 4, m, sizeof m);
        printf("%s%s\n", ok ? "" : "FAILED: ", m);
        if (ok) {
            ok = state_compare(rom, slot, 4, m, sizeof m);
            printf("verify: %s%s\n", ok ? "PASS: " : "FAIL: ", m);
        }
    } else {
        ok = !strcmp(argv[1], "save") ? state_save(rom, slot, m, sizeof m) : state_load(rom, slot, m, sizeof m);
        printf("%s%s\n", ok ? "" : "FAILED: ", m);
    }
    if (paused && ops_session_begin(m, sizeof m)) {
        shell_reset_state();
        shell_cmd(SH_CORE_CTRL, 0, NULL);
        ops_session_end();
    }
    return 0;
}

/* osdkey KEY...: press keys in the in-game menu (testing without a pad):
 * open, up, down, left, right, a, b, start */
static int cmd_osdkey(int argc, char **argv)
{
    static const struct {
        const char *n;
        int bit;
    } k[] = {{"up", USB_PAD_UP},       {"down", USB_PAD_DOWN}, {"left", USB_PAD_LEFT}, {"right", USB_PAD_RIGHT},
             {"a", USB_PAD_A},         {"b", USB_PAD_B},       {"start", USB_PAD_START}};
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "open")) osd_inject(0, true);
        else
            for (size_t j = 0; j < sizeof k / sizeof k[0]; j++)
                if (!strcmp(argv[i], k[j].n)) osd_inject(1 << k[j].bit, false);
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    osd_dump();
    return 0;
}

static int cmd_usb(int argc, char **argv)
{
    const usb_info_t *u = usb_info();
    static const char *stn[] = {"no USB block in this core", "no device", "setting up", "ready", "failed"};
    if (argc > 1 && !strcmp(argv[1], "roles")) {
        if (argc < 4 || argc > 5) {
            printf("usb roles VID PID [all|keyboard|mouse|pad|none] (VID/PID hexadecimal)\n");
            return 1;
        }
        char *ve, *pe;
        unsigned long vid = strtoul(argv[2], &ve, 16), pid = strtoul(argv[3], &pe, 16);
        if (!argv[2][0] || !argv[3][0] || *ve || *pe || vid > 65535 || pid > 65535) return 1;
        int roles = -1;
        if (argc == 5) {
            roles = !strcmp(argv[4], "all") ? 7 : !strcmp(argv[4], "keyboard") ? 2 :
                    !strcmp(argv[4], "mouse") ? 4 : !strcmp(argv[4], "pad") ? 1 :
                    !strcmp(argv[4], "none") ? 0 : -1;
            if (roles < 0) { printf("unknown receiver role\n"); return 1; }
        }
        char msg[120];
        if (!ops_session_begin(msg, sizeof msg)) { printf("%s\n", msg); return 1; }
        bool ok = roles < 0 || usb_set_roles((uint16_t)vid, (uint16_t)pid, (uint8_t)roles);
        unsigned stored = usb_get_roles((uint16_t)vid, (uint16_t)pid);
        if (ok && roles >= 0) usb_core_changed();
        ops_session_end();
        printf("USB roles %04lX:%04lX: %u (pad=1 keyboard=2 mouse=4)%s\n", vid, pid, stored,
               !ok ? " SAVE FAILED" : roles >= 0 ? "; saved, USB setup restarting" : "");
        return ok ? 0 : 1;
    }
    if (argc > 1 && !strcmp(argv[1], "log")) {
        printf("%s", u->log);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "errors")) {
        static char t[USB_ERRLOG * 64];
        usb_errlog_text(t, sizeof t);
        printf("%s", t[0] ? t : "no poll errors logged\n");
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "retry")) {
        usb_core_changed();
        printf("USB: starting over (next menu poll)\n");
        return 0;
    }
    if (argc > 2 && (!strcmp(argv[1], "peek") || !strcmp(argv[1], "poke"))) {
        char m2[120];
        if (!ops_session_begin(m2, sizeof m2)) {
            printf("%s\n", m2);
            return 1;
        }
        shell_reset_state();
        int a = (int)strtol(argv[2], NULL, 0), n = argc > 3 ? (int)strtol(argv[3], NULL, 0) : 1;
        if (shell_present(NULL) && shell_version() >= 3) {
            if (!strcmp(argv[1], "poke")) printf("write 0x%03X = 0x%02X: %s\n", a, n, shell_creg_w8(a, n) ? "ok" : "failed");
            else
                for (int i = 0; i < n && i < 256; i++) printf("%s%02X", i % 16 ? " " : i ? "\n" : "", shell_creg_r8(a + i) & 0xFF);
            printf("\n");
        }
        ops_session_end();
        return 0;
    }
    int want = argc > 2 ? atoi(argv[2]) : -1;
    char msg[120];
    if (!ops_session_begin(msg, sizeof msg)) {
        printf("%s\n", msg);
        return 1;
    }
    shell_reset_state();
    bool v3 = shell_present(NULL) && shell_version() >= 3;
    uint8_t pads[4] = {0}, buf[64];
    if (v3) shell_creg_read(0x020, pads, 4);
    printf("USB: %s%s%s, root %s speed, reports %u, poll errors %lu, retries %lu, watchdog resets %lu\n", stn[u->state],
           u->what[0] ? ": " : "", u->what, u->speed == USB_SPEED_LOW ? "low" : u->speed == USB_SPEED_FULL ? "full" : "-",
           u->reports, (unsigned long)u->errors, (unsigned long)u->retries, (unsigned long)u->watchdog);
    for (int p = 0; p < 2 && v3; p++) {
        uint16_t pad = pads[p * 2] | pads[p * 2 + 1] << 8;
        printf("player %d pad 0x%04X:", p + 1, pad);
        for (int i = 0; i < 16; i++)
            if (pad & (1 << i)) printf(" %s", pad_names[i]);
        printf("\n");
    }
    for (int sl = 0; sl < 4 && v3; sl++) {
        char what[96];
        if (usb_slot_device(sl, what, sizeof what) < 0 || (want >= 0 && want != sl)) continue;
        printf("slot %d: %s\n", sl, what);
        int n = 0;
        if (argc > 1 && !strcmp(argv[1], "report") && usb_read_report(sl, buf, &n)) {
            printf("  last report (%d bytes):", n);
            for (int i = 0; i < n; i++) printf(" %02X", buf[i]);
            printf("\n");
        }
        if (argc > 1 && !strcmp(argv[1], "map") && usb_read_map(sl, buf))
            for (int i = 0; i < 16; i++) {
                const uint8_t *e = buf + i * 4;
                if (!(e[0] & 0x80)) continue;
                printf("  %-6s byte %2d mode %d param 0x%02X extra 0x%02X%s\n", pad_names[i], e[0] & 0x3F, e[1] & 0xF, e[2],
                       e[3], e[1] & 0x80 ? " inverted" : "");
            }
    }
    ops_session_end();
    return 0;
}

startup_t startup;

void app_main(void)
{
    jtag_release(); /* never drive the shared lines until asked */

    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    uint32_t c = esp_rom_crc32_le(0, (const uint8_t *)"123456789", 9);
    printf("\ntangLoader. crc32 self-test %s\n", c == 0xCBF43926 ? "ok" : "MISMATCH");

    /* The console's task first: its stack (8 KB) comes from internal RAM,
     * nearly full (98%, 2026-12-04) and fragmented once WiFi, the web server
     * and the menu are up (largest free block 5.6 KB then). Created here it
     * gets its block; it waits until esp_console_start_repl below. If it
     * still fails, the S3 runs without the console instead of restarting
     * over and over (it did). */
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "tl>";
    rc.task_stack_size = 8192;
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG /* S3: the built-in USB Serial/JTAG port */
    esp_console_dev_usb_serial_jtag_config_t hw = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    esp_err_t ce = esp_console_new_repl_usb_serial_jtag(&hw, &rc, &repl);
#else /* P4 board: the USB-C port's UART bridge */
    esp_console_dev_uart_config_t hw = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    esp_err_t ce = esp_console_new_repl_uart(&hw, &rc, &repl);
#endif
    if (ce != ESP_OK) {
        repl = NULL;
        printf("console: could not start (%s; internal RAM free %u, largest block %u): running without it\n", esp_err_to_name(ce),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    }

    ops_init();
    /* Start the transport only after reading both records. */ /* JTAG path: direct wires or the Nano's USB bridge (link.h) */
    extern void sd_jobs_init(bool);
    bool mounted=storage_init();
    startup.storage_ready = mounted;
    lease_boot(mounted);
    sd_jobs_init(mounted);
    linux_upgrade_boot(mounted && !journal_pending() && !lease_active());
    link_init();
    net_init();
    web_start();
    ops_probe(true);
    volume_init();
    menu_init();
    /* Confirm a trial only after the selected transport initialized and the
     * menu has completed a poll. A disconnected FPGA is allowed. Leave a
     * failed trial online for diagnosis until the operator restarts it. */
    esp_ota_img_states_t ota_st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    if (run && esp_ota_get_state_partition(run, &ota_st) == ESP_OK && ota_st == ESP_OTA_IMG_PENDING_VERIFY) {
        for (int i = 0; i < 150 && !startup_healthy(&startup); ++i)
            vTaskDelay(pdMS_TO_TICKS(100));
        if (startup_healthy(&startup) && esp_ota_mark_app_valid_cancel_rollback() == ESP_OK)
            printf("firmware: new image on %s confirmed\n", run->label);
        else
            printf("firmware: trial unconfirmed; check /api/diagnostics?startup=1 before reboot\n");
    }
    printf("ram: internal free %u, largest block %u after start-up\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));


    if (!repl || !startup.menu_created) return;
    const esp_console_cmd_t cmds[] = {
        {.command = "ram", .help = "internal RAM and PSRAM: free, minimum free, largest block", .func = cmd_ram},
        {.command = "wifi", .help = "wifi [<ssid> <password>]: status / set credentials", .func = cmd_wifi},
        {.command = "cores", .help = "list stored cores", .func = cmd_cores},
        {.command = "load", .help = "load <id>: run a core from FPGA SRAM", .func = cmd_load},
        {.command = "flash", .help = "flash id | verify <id> | write <id> [tail] | backup [id]", .func = cmd_flash},
        {.command = "reload", .help = "FPGA reconfigures from its SPI flash", .func = cmd_reload},
        {.command = "erase", .help = "blank the FPGA (SRAM erase); the menu task recovers by loading core 0", .func = cmd_erase},
        {.command = "delete", .help = "delete <id>: remove a stored core", .func = cmd_delete},
        {.command = "probe", .help = "passive driven/hi-Z check of the JTAG lines", .func = cmd_probe},
        {.command = "jtagmode", .help = "jtagmode [auto | direct | usb]: JTAG path in use / saved setting (applies on restart)", .func = cmd_link},
        {.command = "idcode", .help = "read FPGA IDCODE", .func = cmd_idcode},
        {.command = "status", .help = "FPGA status register and usercode", .func = cmd_status},
        {.command = "speed", .help = "speed [n | spi kHz]: bitstream bit-bang delay, or SPI TCK in kHz (spi 0 = bit-bang)", .func = cmd_speed},
        {.command = "release", .help = "stop driving all JTAG lines", .func = cmd_release},
        {.command = "shell", .help = "shell [clear | stress <n>]: running core's tangLoader shell status / link stress test", .func = cmd_shell},
        {.command = "sd", .help = "sd [read <lba> | stream <lba> <n> | div <n> | uspeed <ns>]: SD card via the shell", .func = cmd_sd},
        {.command = "save", .help = "save [now|test|sdram]: battery save status / save now / card write self-test / engine read vs mirror", .func = cmd_save},
        {.command = "osdkey", .help = "osdkey KEY...: press in-game menu keys (open up down left right a b start)", .func = cmd_osdkey},
        {.command = "state", .help = "state [info|save N|load N|verify N]: save states of the running game (0 = auto)", .func = cmd_state},
        {.command = "volume", .help = "volume [0-31]: master volume (0 mute, 24 unity, 2 dB steps)", .func = cmd_volume},
        {.command = "usb", .help = "usb [report|map [slot]|log|errors|retry|roles VID PID [all|keyboard|mouse|pad|none]|peek <reg> [n]|poke <reg> <v>]: USB input and persistent receiver roles", .func = cmd_usb},
        {.command = "bg", .help = "bg [dim 0-3 | preview N:/path.TLB]: background pictures in the menu core's SDRAM; preview shows one alone until a key", .func = cmd_bg},
        {.command = "menu", .help = "menu [on|off|fine|large|up|down|left|right|select|back]: on-screen menu; no arg prints the screen", .func = cmd_menu},
        {.command = "ls", .help = "ls [path]: list a card directory (0:/ first FAT partition, 1:/ partition 2)", .func = cmd_ls},
    };
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    esp_console_register_help_command();
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
