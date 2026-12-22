#include "startup.h"
#include "scratch.h"
#include "lease.h"
/* HTTP UI + JSON API.
 *   GET  /                      page (web/index.html, embedded)
 *   GET  /api/state             wifi, storage, flash record, FPGA status
 *   GET  /api/cores             stored cores
 *   POST /api/cores[?id=N]      body = core file (128-byte header + payload)
 *   POST /api/cores/N/load      SRAM load
 *   POST /api/cores/N/flash     write to FPGA flash (boot default) + verify
 *   POST /api/cores/N/verify    compare FPGA flash with core N
 *   POST /api/cores/N/promote   swap core N into slot 0 (old core 0 takes slot N), write flash + verify
 *   POST /api/cores/N/up|down   swap with core N-1 / N+1 (never across slot 0)
 *   POST /api/cores/N/delete
 *   POST /api/cores/N/meta?types=nes,fds&db=Nintendo%20-%20...&sys=NES   file types / ROM-info
 *                               system / home-screen system (also on upload: POST /api/cores?id=N&types=...)
 *   POST /api/cores/N/default   make core N its system's main core (the one the home screen launches)
 *   POST /api/play?rom=PATH&core=N  start a card file in stored core N (any core: a test build too)
 *   POST /api/reload            FPGA reconfigures from flash
 *   GET  /api/shell              running core's shell: ID, status, menu flag
 *   GET  /api/creg?addr=A&n=N    read N (1-64) core debug registers from A, inside 0xC00-0xCFF only (reads
 *                                elsewhere can have effects: USB 0x024 clears the latched presses)
 *   GET  /api/card?path=0:/DIR   list a card directory through the shell (read-only)
 *   GET  /api/card/file?path=    download a card file
 *   POST /api/card/file?path=    write a card file into a folder named INFO (ROM info, box art)
 *                                or N:/THEMES/<theme> (pictures)
 *   DELETE /api/card/file?path=  delete one file in an INFO folder, N:/THEMES/<theme> or
 *                                N:/ROMS/<folder> (never a folder)
 *                                or N:/THEMES/<theme>/ (background pictures); 1 MB at most
 *   POST /api/card/file?path=&rom=1  upload a ROM to N:/ROMS/<folder>/<8.3 name> (streamed, never
 *                               replaces a file)
 *   GET  /api/card/crc?path=     a file's CRC-32, whole and without the iNES header
 *   GET  /api/card/folders[?refresh=1]  the card's ROM folders (files a stored core opens)
 *   GET  /api/gameopt?rom=PATH   a ROM's per-game options, per stored core that opens it
 *   POST /api/gameopt?rom=PATH&core=ID  body "Label=Value" lines (empty: all Auto)
 * Card file calls are refused while a game runs (they hold the JTAG lines).
 *   GET  /api/menu               on-screen menu as text
 *   GET  /api/usb                USB input: state, device, pad, set-up log
 *   GET  /api/volume, POST /api/volume?level=0..31   master volume (24 = unity)
 *   POST /api/menu?key=up|down|left|right|select|back  or  ?text=fine|large
 *   GET  /api/states[?rom=KEY]   save states of a game (default: the last launched; slot 0 = auto);
 *                               "running" says whether that game is the one running
 *   GET  /api/states/index[?refresh=1]  every game with states, by platform: key (ROM path), title, states, age
 *   POST /api/states/N/save|load  the running game (paused around it); save: slots 1-4
 *   POST /api/states/N/play?rom=KEY[&core=ID]  start that game from the state (core asked if ambiguous)
 *   GET  /api/states/N/file[?rom=KEY]  download the slot's state file
 *   POST /api/jtag?ir=&dr=&bits=&n=  user register scan (GW_JTAG ER1/ER2 only).
 *                               dr is hex; with n > 1 the values dr, dr+1, ...
 *                               are scanned and every capture is returned.
 * JTAG work runs inside the request (one httpd task) and is serialized with
 * the console by the ops lock. */
#include "web.h"
#include "webguard.h"
#include "esp_app_format.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_random.h"
#include "hostname.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"
#include <errno.h>

#include "arcade.h"
#include "cardfs.h"
#include "menu.h"
#include "padlayout.h"
#include "pads.h"
#include "rominfo.h"
#include "coreopt.h"
#include "state.h"
#include "save.h"
#include "shell.h"
#include "usb.h"
#include "usbclass.h"
#include "volume.h"
#include "esp_heap_caps.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_http_server.h"
#include "gowin.h"
#include "net.h"
#include "ops.h"
#include "link.h"
#include "storage.h"
#include "linux_slot.h"
#include "sysrom.h"

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");
extern const char appearance_js_start[] asm("_binary_appearance_js_start");
extern const char appearance_js_end[] asm("_binary_appearance_js_end");

static TL_SCRATCH char s_json[4096];

/* WEB_TRACE_BEGIN: bounded observation only; no timeout/chunking changes.
 * The HTTP task is single-threaded. Keep completed records in PSRAM so the
 * diagnostic does not consume the scarce internal heap being measured.
 * A stuck request cannot serve diagnostics; its completed/failed record is
 * retained once the task returns. Longest request survives ring wrap. */
#define WEB_TRACE_N 16
typedef struct {
    uint32_t seq, free_start, largest_start, largest_min, bytes, calls;
    int64_t start_us, total_us, send_us, max_send_us;
    int result, send_errno, rssi;
    char path[64];
} web_trace_t;
static struct {
    web_trace_t current, ring[WEB_TRACE_N], longest;
    uint32_t count;
    bool active;
} *s_trace;

static void trace_begin(const char *uri)
{
    if (!s_trace) return;
    web_trace_t *t = &s_trace->current;
    memset(t, 0, sizeof *t);
    t->seq = ++s_trace->count;
    size_t n = strcspn(uri, "?"); /* do not retain ROM paths/query values */
    snprintf(t->path, sizeof t->path, "%.*s", (int)n, uri);
    t->free_start = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    t->largest_start = t->largest_min = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    wifi_ap_record_t ap;
    t->rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
    t->start_us = esp_timer_get_time();
    s_trace->active = true;
}
static void trace_finish(int result)
{
    if (!s_trace || !s_trace->active) return;
    web_trace_t *t = &s_trace->current;
    t->total_us = esp_timer_get_time() - t->start_us;
    t->result = result;
    s_trace->ring[(t->seq - 1) % WEB_TRACE_N] = *t;
    if (!s_trace->longest.seq || t->total_us > s_trace->longest.total_us)
        s_trace->longest = *t;
    s_trace->active = false;
}
static int trace_send(httpd_handle_t hd, int fd, const char *buf, size_t len, int flags)
{
    (void)hd;
    if (!buf) return HTTPD_SOCK_ERR_INVALID;
    bool active = s_trace && s_trace->active;
    if (active) {
        uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (largest < s_trace->current.largest_min) s_trace->current.largest_min = largest;
    }
    int64_t start = esp_timer_get_time();
    int ret = send(fd, buf, len, flags);
    int saved_errno = errno;
    if (active) {
        web_trace_t *t = &s_trace->current;
        int64_t elapsed = esp_timer_get_time() - start;
        t->send_us += elapsed;
        if (elapsed > t->max_send_us) t->max_send_us = elapsed;
        t->calls++;
        if (ret > 0) t->bytes += ret;
        if (ret < 0) t->send_errno = saved_errno;
    }
    /* Identical error mapping to ESP-IDF 6.0.2 httpd_default_send. */
    if (ret < 0) {
        switch (saved_errno) {
        case EAGAIN: case EINTR: ret = HTTPD_SOCK_ERR_TIMEOUT; break;
        case EINVAL: case EBADF: case EFAULT: case ENOTSOCK: ret = HTTPD_SOCK_ERR_INVALID; break;
        default: ret = HTTPD_SOCK_ERR_FAIL; break;
        }
    }
    errno = saved_errno;
    return ret;
}
/* WEB_TRACE_END */

static void json_str(char *out, size_t n, const char *s)
{
    size_t o = 0;
    if (n < 3) return;
    out[o++] = '"';
    for (; *s && o + 7 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            out[o++] = '\\';
            out[o++] = c;
        } else if (c < 0x20) {
            o += snprintf(out + o, n - o, "\\u%04x", c);
        } else {
            out[o++] = c;
        }
    }
    out[o++] = '"';
    out[o] = 0;
}

static esp_err_t send_json(httpd_req_t *req, const char *body)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

static esp_err_t send_result(httpd_req_t *req, bool ok, const char *msg, int id)
{
    char m[200], body[300];
    json_str(m, sizeof m, msg);
    snprintf(body, sizeof body, "{\"ok\":%s,\"id\":%d,\"msg\":%s}", ok ? "true" : "false", id, m);
    if (!ok) httpd_resp_set_status(req, "409 Conflict");
    return send_json(req, body);
}

static esp_err_t h_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start - 1);
}

static esp_err_t h_appearance(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/javascript; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, appearance_js_start, appearance_js_end - appearance_js_start - 1);
}

static uint32_t s_boot_id;
static esp_err_t h_hostname(httpd_req_t *req)
{
    char query[80], name[TL_HOST_LEN];
    if (httpd_req_get_url_query_str(req, query, sizeof query) != ESP_OK ||
        httpd_query_key_value(query, "name", name, sizeof name) != ESP_OK || !tl_hostname_valid(name))
        return send_result(req, false, "Use 1-31 lowercase letters, digits or internal hyphens, including a letter.", -1);
    bool ok = net_save_hostname(name);
    return send_result(req, ok, ok ? "Saved for next restart" : "Could not save device name", -1);
}

static esp_err_t h_state(httpd_req_t *req)
{
    char wifi[160], wj[200];
    net_describe(wifi, sizeof wifi);
    json_str(wj, sizeof wj, wifi);
    size_t total, used;
    storage_usage(&total, &used);
    ops_state_t st = {0};
    bool busy = ops_busy();
    bool have = !busy && ops_status(false, &st);
    if (busy) ops_flash_record(&st.flash_core, &st.flash_crc);
    link_status_t ls;
    link_status(&ls);
    char lstate[200], lreason[260], levents[900], lhint[420];
    json_str(lstate, sizeof lstate, ls.state);
    json_str(lreason, sizeof lreason, ls.reason);
    json_str(levents, sizeof levents, link_events());
    json_str(lhint, sizeof lhint, link_hint());
    snprintf(s_json, sizeof s_json,
             "{\"hostname\":\"%s\",\"saved_hostname\":\"%s\",\"catalog\":\"%08lx-%lu-%lu-%lu\","
             "\"wifi\":%s,\"storage\":{\"total\":%u,\"used\":%u},"
             "\"flash\":{\"core\":%d,\"crc\":%lu},\"busy\":%s,"
             "\"fpga\":{\"sampled\":%s,\"bus_clear\":%s,\"idcode\":%lu,\"status\":%lu,\"usercode\":%lu,\"done\":%s},"
             "\"link\":{\"mode\":\"%s\",\"saved\":\"%s\",\"active\":\"%s\",\"state\":%s,\"reason\":%s,\"events\":%s,\"hint\":%s,\"usb_up\":%s,\"bridge_offered\":%s,\"direct\":\"%s\"}}",
             net_hostname(), net_saved_hostname(), (unsigned long)s_boot_id,
             (unsigned long)storage_gen(), (unsigned long)storage_sets_gen(), (unsigned long)menu_discovery_gen(),
             wj, (unsigned)total, (unsigned)used, st.flash_core, (unsigned long)st.flash_crc,
             busy ? "true" : "false", st.sampled ? "true" : "false", have ? "true" : "false", (unsigned long)st.idcode,
             (unsigned long)st.status, (unsigned long)st.usercode,
             have && (st.status & GW_STATUS_DONE_FINAL) ? "true" : "false", link_mode_name(ls.mode),
             link_mode_name(link_mode()), ls.active, lstate, lreason, levents, lhint,
             link_usb_up() ? "true" : "false", link_bridge_offered() ? "true" : "false", link_direct_verified());
    return send_json(req, s_json);
}

typedef struct {
    size_t o;
    bool first;
    httpd_req_t *req; /* the list goes out in chunks: any number of cores (ids 0-CORE_ID_MAX) */
    bool err;
} list_ctx_t;

static void url_decode(char *s);

static void list_cb(int id, const core_header_t *h, void *vctx)
{
    list_ctx_t *c = vctx;
    char name[160], created[80], types[2 * CORE_TYPES_MAX + 4], db[2 * CORE_DB_MAX + 4], sys[2 * CORE_SYS_MAX + 4];
    core_meta_t m;
    storage_meta_get(id, &m);
    json_str(name, sizeof name, h->name);
    json_str(created, sizeof created, h->created);
    json_str(types, sizeof types, m.types);
    json_str(db, sizeof db, m.db);
    json_str(sys, sizeof sys, m.sys);
    /* arcade set list (tangCade docs/LOADING.md): what the library knows of this image */
    static uint8_t *st; /* AS1_BYTES, PSRAM */
    if (!st) st = heap_caps_malloc(AS1_BYTES, MALLOC_CAP_SPIRAM);
    char why[STORAGE_SETS_REASON], sets_s[STORAGE_SETS_REASON + 40], sets[2 * sizeof sets_s + 4];
    int ss = st ? storage_sets_get(id, st, why, sizeof why) : STORAGE_SETS_NONE;
    sets_s[0] = 0;
    if (ss == STORAGE_SETS_OK) {
        int k = as1_count_sets(st, AS1_BYTES); /* bounded: a full list has no NUL */
        snprintf(sets_s, sizeof sets_s, "%d set%s", k, k == 1 ? "" : "s");
    } else if (ss == STORAGE_SETS_BAD) snprintf(sets_s, sizeof sets_s, "no usable set list (%s)", why);
    else if (!strcasecmp(m.sys, "Arcade"))
        snprintf(sets_s, sizeof sets_s, menu_arcade_failed(id) ? "set list could not be read or saved: Refresh library retries" : "game discovery pending");
    json_str(sets, sizeof sets, sets_s);
    if (c->o + 800 > sizeof s_json) { /* buffer nearly full: send what is there, start again */
        if (!c->err && httpd_resp_send_chunk(c->req, s_json, c->o) != ESP_OK) c->err = true;
        c->o = 0;
    }
    c->o += snprintf(s_json + c->o, sizeof s_json - c->o,
                     "%s{\"id\":%d,\"name\":%s,\"size\":%lu,\"comp\":%lu,\"format\":%lu,"
                     "\"created\":%s,\"usercode\":%lu,\"crc\":%lu,\"types\":%s,\"db\":%s,\"sys\":%s,\"main\":%s,\"sets\":%s}",
                     c->first ? "" : ",", id, name, (unsigned long)h->data_len,
                     (unsigned long)h->comp_len, (unsigned long)h->comp_format, created,
                     (unsigned long)h->usercode, (unsigned long)h->data_crc32, types, db, sys, storage_is_main(id) ? "true" : "false", sets);
    c->first = false;
}

/* types=, db=, sys= and label= over the core's current values.
 * *have: bit 0 types, bit 1 db, bit 2 sys, bit 3 label. False with a reason when one is too long. */
static bool meta_query(httpd_req_t *req, int id, core_meta_t *m, int *have, char *err, size_t errlen)
{
    static char q[600];
    char v[3 * CORE_DB_MAX + 4];
    storage_meta_get(id, m);
    *have = 0;
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK) return true;
    static const struct {
        const char *key;
        size_t off, n;
    } f[] = {{"types", offsetof(core_meta_t, types), CORE_TYPES_MAX},
             {"db", offsetof(core_meta_t, db), CORE_DB_MAX},
             {"sys", offsetof(core_meta_t, sys), CORE_SYS_MAX},
             {"label", offsetof(core_meta_t, label), CORE_LABEL_MAX}};
    for (unsigned i = 0; i < sizeof f / sizeof f[0]; i++) {
        esp_err_t e = httpd_query_key_value(q, f[i].key, v, sizeof v);
        if (e == ESP_ERR_NOT_FOUND) continue;
        if (e == ESP_OK) url_decode(v);
        if (e != ESP_OK || strlen(v) >= f[i].n) {
            snprintf(err, errlen, "%s too long (at most %u characters)", f[i].key, (unsigned)f[i].n - 1);
            return false;
        }
        snprintf((char *)m + f[i].off, f[i].n, "%s", v);
        *have |= 1 << i;
    }
    return true;
}

static esp_err_t h_cores(httpd_req_t *req)
{
    list_ctx_t c = {.o = 0, .first = true, .req = req};
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    c.o += snprintf(s_json, sizeof s_json, "[");
    storage_list(list_cb, &c);
    c.o += snprintf(s_json + c.o, sizeof s_json - c.o, "]");
    if (c.err || httpd_resp_send_chunk(req, s_json, c.o) != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t h_upload(httpd_req_t *req)
{
    int id = -1;
    static char q[600];
    char v[8];
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK &&
        httpd_query_key_value(q, "id", v, sizeof v) == ESP_OK)
        id = atoi(v);
    if (id > CORE_ID_MAX) return send_result(req, false, "id out of range", -1);
    core_meta_t meta;
    int have_meta;
    char merr[100];
    if (!meta_query(req, id < 0 ? 0 : id, &meta, &have_meta, merr, sizeof merr)) return send_result(req, false, merr, -1);
    if (req->content_len < sizeof(core_header_t) || req->content_len > CORE_MAX_DATA + 4096)
        return send_result(req, false, "bad upload size", -1);

    FILE *f = storage_upload_begin();
    if (!f) return send_result(req, false, "cannot create file", -1);
    static char buf[4096];
    size_t left = req->content_len;
    while (left) {
        int r = httpd_req_recv(req, buf, left < sizeof buf ? left : sizeof buf);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0 || fwrite(buf, 1, r, f) != (size_t)r) {
            storage_upload_abort(f);
            return send_result(req, false, "upload interrupted or storage full", -1);
        }
        left -= r;
    }
    char err[120];
    int got = storage_upload_commit(f, id, err, sizeof err);
    if (got < 0) return send_result(req, false, err, -1);
    core_header_t h;
    storage_header(got, &h);
    char msg[200];
    snprintf(msg, sizeof msg, "stored '%s' as core %d", h.name, got);
    if (have_meta) {
        core_meta_t m;
        storage_meta_get(got, &m); /* kept from the core it replaced, if any */
        if (have_meta & 1) snprintf(m.types, sizeof m.types, "%s", meta.types);
        if (have_meta & 2) snprintf(m.db, sizeof m.db, "%s", meta.db);
        if (have_meta & 4) snprintf(m.sys, sizeof m.sys, "%s", meta.sys);
        char err[100];
        if (storage_meta_set(got, &m, err, sizeof err)) {
            storage_meta_get(got, &m);
            snprintf(msg + strlen(msg), sizeof msg - strlen(msg), ", opens: %s%s%s%s%s", m.types[0] ? m.types : "(none)",
                     m.sys[0] ? "; system " : "", m.sys, m.sys[0] && !storage_is_main(got) ? " (not its main core)" : "",
                     !strcasecmp(m.sys, "Arcade") && storage_sets_get(got, NULL, NULL, 0) == STORAGE_SETS_NONE
                         ? "; installed, game discovery pending" : "");
        }
        else
            snprintf(msg + strlen(msg), sizeof msg - strlen(msg), " (file types not set: %s)", err);
    }
    printf("web: %s\n", msg);
    return send_result(req, true, msg, got);
}

static esp_err_t h_core_action(httpd_req_t *req)
{
    /* /api/cores/<id>/<action> */
    const char *p = req->uri + strlen("/api/cores/");
    char *end;
    long id = strtol(p, &end, 10);
    if (end == p || *end != '/' || id < 0 || id > CORE_ID_MAX)
        return send_result(req, false, "bad core id", -1);
    char action[16]; /* the URI carries the query too: the action ends at '?' */
    snprintf(action, sizeof action, "%.*s", (int)strcspn(end + 1, "?"), end + 1);
    char msg[320];
    bool ok;
    if (!strcmp(action, "load")) {
        core_header_t header;
        if (storage_header(id, &header) && linux_slot(id, &header) && !usb_has_full_speed_keyboard())
            return send_result(req, false, LINUX_KEYBOARD_MSG, -1);
        /* a core with system ROMs starts as a launch with no file (the menu's
         * root list does the same; docs/CORE_PROTOCOL.md, "System ROMs") */
        static uint8_t sd[SYSROM_DESC_LEN];
        static sysrom_t sr[SYSROM_MAX];
        if (storage_sys_get(id, sd)) ok = menu_play(id, "", -1, msg, sizeof msg);
        else {
            save_before_replace(); /* the running game's save first, as Exit does */
            ok = ops_load(id, false, msg, sizeof msg);
            char m2[120];
            bool sys = false;
            if (ok && ops_session_begin(m2, sizeof m2)) { /* first start: does it have them? */
                shell_reset_state();
                int r = shell_present(NULL) ? sysrom_read_core(sd) : -1;
                sys = r > 0 && sysrom_parse(sd, sizeof sd, sr, SYSROM_MAX) > 0;
                if (r == 0) storage_sys_put(id, NULL); /* it has none (the menu's Start line goes) */
                ops_session_end();
            }
            if (sys) {
                storage_sys_put(id, sd);
                ok = menu_play(id, "", -1, msg, sizeof msg);
            }
        }
    } else if (!strcmp(action, "flash")) {
        ok = ops_flash_write(id, false, false, msg, sizeof msg);
    } else if (!strcmp(action, "up") || !strcmp(action, "down")) {
        int to = id + (!strcmp(action, "up") ? -1 : 1);
        if (id == 0 || to == 0) {
            snprintf(msg, sizeof msg, "slot 0 is the boot default: use 'Make core 0 + default' to change it");
            ok = false;
        } else if (to > 99) {
            snprintf(msg, sizeof msg, "no slot %d", to);
            ok = false;
        } else
            ok = ops_swap(id, to, msg, sizeof msg);
    } else if (!strcmp(action, "promote")) {
        ok = ops_promote(id, msg, sizeof msg);
    } else if (!strcmp(action, "verify")) {
        ok = ops_flash_verify(id, false, msg, sizeof msg);
    } else if (!strcmp(action, "meta")) {
        core_header_t h;
        core_meta_t m;
        int have;
        if (!storage_header(id, &h)) {
            ok = false;
            snprintf(msg, sizeof msg, "core %ld not found", id);
        } else if (!(ok = meta_query(req, id, &m, &have, msg, sizeof msg))) {
        } else if (!have) {
            ok = false;
            snprintf(msg, sizeof msg, "give types=, db=, sys= and/or label=");
        } else if ((ok = storage_meta_set(id, &m, msg, sizeof msg))) {
            storage_meta_get(id, &m);
            if (have == 8) snprintf(msg, sizeof msg, "core %ld display name saved", id);
            else snprintf(msg, sizeof msg, "core %ld opens: %s%s%s; %s%s%s", id, m.types[0] ? m.types : "(none)",
                     m.db[0] ? "; ROM info: " : "", m.db, m.sys[0] ? "system " : "not on the home screen (no system)",
                     m.sys, m.sys[0] ? (storage_is_main(id) ? " (main core)" : " (not its main core)") : "");
        }
    } else if (!strcmp(action, "default")) {
        ok = storage_make_default(id, msg, sizeof msg);
    } else if (!strcmp(action, "delete")) {
        if (ops_busy()) {
            ok = false;
            snprintf(msg, sizeof msg, "busy");
        } else {
            ok = storage_delete(id);
            snprintf(msg, sizeof msg, ok ? "core %ld deleted" : "core %ld not found", id);
        }
    } else {
        return send_result(req, false, "unknown action", id);
    }
    printf("web: %s\n", msg);
    return send_result(req, ok, msg, id);
}

/* POST /api/play?rom=N:/PATH&core=ID: the file in that stored core, whatever
 * its system or file types (testing a build that is not the home screen's) */
static esp_err_t h_play(httpd_req_t *req)
{
    static char q[700];
    char rom[260], v[8], msg[200];
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK || httpd_query_key_value(q, "rom", rom, sizeof rom) != ESP_OK ||
        httpd_query_key_value(q, "core", v, sizeof v) != ESP_OK)
        return send_result(req, false, "give rom=N:/PATH and core=ID", -1);
    url_decode(rom);
    int id = atoi(v);
    core_header_t h;
    if (id < 0 || id > CORE_ID_MAX || !storage_header(id, &h)) return send_result(req, false, "no such core", -1);
    if (!(rom[0] >= '0' && rom[0] <= '1' && rom[1] == ':' && rom[2] == '/' && rom[3]))
        return send_result(req, false, "rom must be a card path (0:/ROMS/...)", id);
    lease_web_end();
    bool ok = menu_play(id, rom, -1, msg, sizeof msg);
    printf("web: play %s in core %d: %s\n", rom, id, msg);
    return send_result(req, ok, msg, id);
}

static esp_err_t h_reload(httpd_req_t *req)
{
    char msg[120];
    bool ok = ops_reload(false, msg, sizeof msg);
    return send_result(req, ok, msg, -1);
}

static esp_err_t h_jtag(httpd_req_t *req)
{
    char q[96], v[16];
    int ir = 0x42, bits = 32, n = 1;
    uint32_t dr = 0;
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) {
        if (httpd_query_key_value(q, "ir", v, sizeof v) == ESP_OK) ir = (int)strtol(v, NULL, 0);
        if (httpd_query_key_value(q, "dr", v, sizeof v) == ESP_OK) dr = strtoul(v, NULL, 16);
        if (httpd_query_key_value(q, "bits", v, sizeof v) == ESP_OK) bits = atoi(v);
        if (httpd_query_key_value(q, "n", v, sizeof v) == ESP_OK) n = atoi(v);
    }
    enum { MAXN = 256 };
    if (n < 1 || n > MAXN) return send_result(req, false, "n must be 1..256", -1);
    static uint32_t out[MAXN], in[MAXN];
    for (int i = 0; i < n; i++) out[i] = dr + (uint32_t)i;
    char msg[120];
    bool ok = ops_user_scan((uint8_t)ir, out, in, n, bits, msg, sizeof msg);
    if (!ok) return send_result(req, false, msg, -1);
    size_t o = snprintf(s_json, sizeof s_json, "{\"ok\":true,\"in\":[");
    for (int i = 0; i < n && o + 16 < sizeof s_json; i++)
        o += snprintf(s_json + o, sizeof s_json - o, "%s%lu", i ? "," : "", (unsigned long)in[i]);
    snprintf(s_json + o, sizeof s_json - o, "]}");
    return send_json(req, s_json);
}

static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '%' && s[1] && s[2]) {
            char h[3] = {s[1], s[2], 0};
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else *o++ = *s == '+' ? ' ' : *s;
    }
    *o = 0;
}

static esp_err_t h_shell(httpd_req_t *req)
{
    char msg[160];
    bool ok = card_shell_status(msg, sizeof msg);
    return send_result(req, ok, msg, -1);
}

/* GET /api/creg?addr=0xC00&n=12: the core's debug registers (0xC00-0xCFF, CORE_PROTOCOL.md's debug
 * range) only: a read of another register can change state (USB 0x024 clears the latched presses) */
static esp_err_t h_creg(httpd_req_t *req)
{
    char q[64], v[16];
    long a = -1, n = 1;
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) {
        if (httpd_query_key_value(q, "addr", v, sizeof v) == ESP_OK) a = strtol(v, NULL, 0);
        if (httpd_query_key_value(q, "n", v, sizeof v) == ESP_OK) n = strtol(v, NULL, 0);
    }
    /* the upper bound before a + n, so a huge parsed address can't overflow the sum */
    /* 0xC00-0xCFF, or DOSPGA's game pad block 0x400-0x47F (reads only) */
    bool pad = a >= 0x400 && a + n <= 0x480;
    if (!pad && (a < 0xC00 || a > 0xCFF || a + n > 0xD00)) return send_result(req, false, "addr and n inside 0xC00-0xCFF or 0x400-0x47F, n 1-64", -1);
    if (n < 1 || n > 64) return send_result(req, false, "n 1-64", -1);
    char m[120];
    if (!ops_session_begin(m, sizeof m)) return send_result(req, false, m, -1);
    shell_reset_state();
    uint8_t d[64];
    bool ok = shell_present(NULL) && shell_version() >= 3 && shell_creg_read((uint16_t)a, d, (int)n);
    ops_session_end();
    if (!ok) return send_result(req, false, "the core did not answer", -1);
    char out[64 * 3 + 64];
    int L = snprintf(out, sizeof out, "{\"ok\":true,\"addr\":%ld,\"data\":\"", a);
    for (int i = 0; i < n; i++) L += snprintf(out + L, sizeof out - L, "%s%02X", i ? " " : "", d[i]);
    snprintf(out + L, sizeof out - L, "\"}");
    return send_json(req, out);
}

typedef struct {
    char *buf;
    size_t len, cap;
    bool first;
    const char *games;
} lsbuf_t;

static void ls_json(const char *name, uint32_t size, bool dir, void *ctx)
{
    lsbuf_t *b = ctx;
    char nj[600];
    json_str(nj, sizeof nj, name);
    if (b->len + strlen(nj) + 64 >= b->cap) return; /* truncated */
    char format[20]="";
    if(b->games && !dir && strlen(name)<=12){
        char full[100];
        snprintf(full,sizeof full,"%.72s%s%.12s",b->games,b->games[strlen(b->games)-1]=='/'?"":"/",name);
        snprintf(format,sizeof format,",\"dos\":%d",dos_binary(full));
    }
    b->len += snprintf(b->buf + b->len, b->cap - b->len, "%s{\"name\":%s,\"size\":%lu,\"dir\":%s%s}",
                       b->first ? "" : ",", nj, (unsigned long)size, dir ? "true" : "false",format);
    b->first = false;
}

#include "jobs.inc"
#include "web.inc"
#include "endpoint.inc"
static esp_err_t h_card(httpd_req_t *req)
{
    char q[300], path[260] = "0:/";
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK &&
        httpd_query_key_value(q, "path", path, sizeof path) == ESP_OK)
        url_decode(path);
    lsbuf_t b = {.cap = 128 * 1024, .first = true};
    b.buf = heap_caps_malloc(b.cap, MALLOC_CAP_SPIRAM);
    if (!b.buf) return send_result(req, false, "out of memory", -1);
    b.len = snprintf(b.buf, b.cap, "{\"ok\":true,\"entries\":[");
    char msg[160];
    char mode[4];
    if(!strncasecmp(path,"0:/GAMES",8) && (path[8]==0 || path[8]=='/') &&
       strlen(path)<=72 && !strstr(path,"..") &&
       httpd_req_get_url_query_str(req,q,sizeof q)==ESP_OK &&
       httpd_query_key_value(q,"dos",mode,sizeof mode)==ESP_OK && !strcmp(mode,"1"))
        b.games=path;
    bool ok = card_ls(path, ls_json, &b, msg, sizeof msg);
    esp_err_t e;
    if (!ok) e = send_result(req, false, msg, -1);
    else {
        char mj[200];
        json_str(mj, sizeof mj, msg);
        b.len += snprintf(b.buf + b.len, b.cap - b.len, "],\"msg\":%s}", mj);
        e = send_json(req, b.buf);
    }
    heap_caps_free(b.buf);
    return e;
}

/* path= from the query (decoded); false (reply sent) if missing or a game runs */
static bool card_path_arg(httpd_req_t *req, char *path, size_t n, esp_err_t *e)
{
    char q[400];
    path[0] = 0;
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK && httpd_query_key_value(q, "path", path, n) == ESP_OK)
        url_decode(path);
    if (!path[0] || path[1] != ':') {
        *e = send_result(req, false, "path=0:/... needed", -1);
        return false;
    }
    if (menu_game_running()) {
        *e = send_result(req, false, "a game is running: go back to the menu first", -1);
        return false;
    }
    return true;
}

typedef struct {
    httpd_req_t *req;
    size_t sent;
} fdl_t;

static bool file_chunk(void *vctx, const uint8_t *d, size_t len)
{
    fdl_t *c = vctx;
    if (!c->sent) {
        httpd_resp_set_type(c->req, "application/octet-stream");
        httpd_resp_set_hdr(c->req, "Cache-Control", "no-store");
    }
    c->sent += len;
    return httpd_resp_send_chunk(c->req, (const char *)d, len) == ESP_OK;
}

static esp_err_t h_card_file(httpd_req_t *req)
{
    char path[300], msg[200];
    esp_err_t e;
    if (!card_path_arg(req, path, sizeof path, &e)) return e;
    fdl_t ctx = {.req = req};
    bool ok = rominfo_file_read(path, file_chunk, &ctx, msg, sizeof msg);
    if (ok) return httpd_resp_send_chunk(req, NULL, 0);
    if (ctx.sent) return ESP_FAIL;
    httpd_resp_set_status(req, "404 Not Found");
    return send_result(req, false, msg, -1);
}

static int rom_recv(void *ctx, uint8_t *buf, size_t n)
{
    for (int tries = 0; tries < 20; tries++) {
        int r = httpd_req_recv((httpd_req_t *)ctx, (char *)buf, n);
        if (r != HTTPD_SOCK_ERR_TIMEOUT) return r;
    }
    return -1;
}

static esp_err_t h_card_file_put(httpd_req_t *req)
{
    char path[300], msg[200];
    esp_err_t e;
    if (!card_path_arg(req, path, sizeof path, &e)) return e;
    size_t len = req->content_len;
    char q[400], v[4] = "";
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "rom", v, sizeof v);
    if (v[0] == '1') {   /* rom=1: a new ROM, streamed to N:/ROMS/<folder>/<name>, never replacing a file */
        if (len > 16 * 1024 * 1024) return send_result(req, false, "file too large (16 MB at most)", -1);
        bool ok = rominfo_rom_upload(path, len, rom_recv, req, msg, sizeof msg);
        printf("web: %s\n", msg);
        return send_result(req, ok, msg, -1);
    }
    if (len > 1024 * 1024) return send_result(req, false, "file too large (1 MB at most)", -1);
    uint8_t *buf = heap_caps_malloc(len ? len : 1, MALLOC_CAP_SPIRAM);
    if (!buf) return send_result(req, false, "out of memory", -1);
    size_t got = 0;
    while (got < len) {
        int r = httpd_req_recv(req, (char *)buf + got, len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) {
            heap_caps_free(buf);
            return ESP_FAIL;
        }
        got += r;
    }
    bool staged_art = httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK &&
                      httpd_query_key_value(q, "staged", v, sizeof v) == ESP_OK && !strcmp(v, "1");
    bool ok = rominfo_file_write(path, buf, len, staged_art, msg, sizeof msg);
    heap_caps_free(buf);
    printf("web: %s\n", msg);
    return send_result(req, ok, msg, -1);
}

/* DELETE /api/card/file?path=: one file where POST may write (rominfo_file_delete) */
static esp_err_t h_card_file_delete(httpd_req_t *req)
{
    char path[300], msg[200];
    esp_err_t e;
    if (!card_path_arg(req, path, sizeof path, &e)) return e;
    bool ok = rominfo_file_delete(path, msg, sizeof msg);
    printf("web: %s\n", msg);
    return send_result(req, ok, msg, -1);
}

static esp_err_t h_card_crc(httpd_req_t *req)
{
    char path[300], msg[200];
    esp_err_t e;
    if (!card_path_arg(req, path, sizeof path, &e)) return e;
    uint32_t size = 0, c = 0, c2 = 0;
    if (!rominfo_crc(path, &size, &c, &c2, msg, sizeof msg)) return send_result(req, false, msg, -1);
    char js[160];
    snprintf(js, sizeof js, "{\"ok\":true,\"size\":%lu,\"crc\":\"%08lX\",\"crc_nohdr\":\"%08lX\"}",
             (unsigned long)size, (unsigned long)c, (unsigned long)c2);
    return send_json(req, js);
}

/* One HTTP task sends each response synchronously. These two handlers can
 * share a PSRAM workspace, leaving internal RAM for Wi-Fi and TCP buffers. */
typedef struct {
    char txt[128 * 37 + 64], js[(128 * 37 + 64) * 2 + 1160];
} menu_response_t;
typedef struct {
    char js[10240], pads[1280], el[USB_ERRLOG * 64], elj[USB_ERRLOG * 70];
    char iss[1400], devs[1400];
} usb_response_t;
static union {
    menu_response_t menu;
    usb_response_t usb;
} *s_response;

static esp_err_t h_menu_get(httpd_req_t *req)
{
    if (!s_response) return send_result(req, false, "web response memory unavailable", -1);
    menu_response_t *b = &s_response->menu;
    menu_screen_text(b->txt, sizeof b->txt);
    json_str(b->js + 1100, sizeof b->js - 1100, b->txt);
    char head[1100];
    uint32_t bad, fixed;
    shell_write_errors(&bad, &fixed);
    char sn[200], snj[420];
    int sel = menu_selected(sn, sizeof sn);
    json_str(snj, sizeof snj, sn);
    char art[200], artj[420];
    menu_art_last(art, sizeof art);
    json_str(artj, sizeof artj, art);
    int hl = snprintf(head, sizeof head,
                      "{\"ok\":true,\"sel\":%d,\"sel_name\":%s,\"art\":%s,\"active\":%s,\"polling\":%s,\"fine\":%s,\"write_errors\":%lu,\"write_fixed\":%lu,\"screen\":",
                      sel, snj, artj, menu_active() ? "true" : "false", menu_enabled() ? "true" : "false",
                      menu_fine() ? "true" : "false", (unsigned long)bad, (unsigned long)fixed);
    memmove(b->js + hl, b->js + 1100, strlen(b->js + 1100) + 1);
    memcpy(b->js, head, hl);
    strcat(b->js, "}");
    return send_json(req, b->js);
}

static esp_err_t h_menu_post(httpd_req_t *req)
{
    char q[64], v[16];
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK) return send_result(req, false, "key or text missing", -1);
    if (httpd_query_key_value(q, "key", v, sizeof v) == ESP_OK) {
        int k = !strcmp(v, "up") ? MENU_KEY_UP : !strcmp(v, "down") ? MENU_KEY_DOWN : !strcmp(v, "select") ? MENU_KEY_SELECT
              : !strcmp(v, "back") ? MENU_KEY_BACK : !strcmp(v, "left") ? MENU_KEY_LEFT
              : !strcmp(v, "right") ? MENU_KEY_RIGHT : 0;
        if (!k) return send_result(req, false, "key must be up, down, left, right, select or back", -1);
        menu_key(k);
        return send_result(req, true, menu_active() ? "key queued" : "key queued, but the menu core is not running", -1);
    }
    if (httpd_query_key_value(q, "text", v, sizeof v) == ESP_OK) {
        menu_set_fine(!strcmp(v, "fine"));
        return send_result(req, true, menu_fine() ? "text 1x (128x37)" : "text 2x (64x18)", -1);
    }
    return send_result(req, false, "key or text missing", -1);
}

static esp_err_t h_volume(httpd_req_t *req)
{
    char q[64], v[12];
    if (req->method == HTTP_POST) {
        if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK)
            return send_result(req, false, "give level, output or seamless", -1);
        if (httpd_query_key_value(q, "seamless", v, sizeof v) == ESP_OK) {
            if (strcmp(v, "0") && strcmp(v, "1")) return send_result(req, false, "seamless must be 0 or 1", -1);
            if (!audio_seamless_set(v[0] == '1')) return send_result(req, false, "could not save switching preference", -1);
        } else if (httpd_query_key_value(q, "output", v, sizeof v) == ESP_OK) {
            int route = 1;
            while (route <= 3 && strcasecmp(v, audio_route_name(route))) route++;
            if (route > 3) return send_result(req, false, "choose Speaker, HDMI or Both", -1);
            if (!audio_route_set(route)) return send_result(req, false, "could not save audio output", -1);
        } else if (httpd_query_key_value(q, "level", v, sizeof v) == ESP_OK) volume_set(atoi(v));
        else return send_result(req, false, "give level, output or seamless", -1);
    }
    char js[256];
    int lv = volume_get(), applied = audio_route_applied();
    snprintf(js, sizeof js, "{\"ok\":true,\"level\":%d,\"db\":%d,\"mute\":%s,\"output\":\"%s\",\"routing\":%s,\"active_output\":\"%s\",\"seamless\":%s,\"switchable\":%s,\"active_seamless\":%d}",
             lv, (lv - 24) * 2, lv ? "false" : "true", audio_route_name(audio_route_get()),
             audio_route_supported() ? "true" : "false", applied ? audio_route_name(applied) : "",
             audio_seamless_get() ? "true" : "false", audio_seamless_supported() ? "true" : "false", audio_seamless_applied());
    return send_json(req, js);
}

/* Tie a reset to the same model and interface the user saw. Never
 * reset an alternate map or race an edit on the Controllers screen. */
static bool primary_pad(int slot, usb_slot_t *u, char key[24])
{
    if (!usb_slot_get(slot, u) || !u->can_setup) return false;
    snprintf(key, 24, "%d-%04X%04X-%02X", slot, u->vid, u->pid, u->iface);
    return true;
}

static bool pad_reset_allowed(const usb_slot_t *u)
{
    return menu_active() && !pads_is_open() && u->core == PADLAYOUT_MENU_CORE &&
           u->layout != PADLAYOUT_CORE && usb_info()->state == USB_ST_READY;
}

static esp_err_t h_pad_reset(httpd_req_t *req, const char *target)
{
    char msg[128], key[24];
    if (!ops_session_begin(msg, sizeof msg)) return send_result(req, false, msg, -1);
    usb_save_t result = USB_SAVE_FAILED;
    snprintf(msg, sizeof msg, "Return to the loader, close Controllers and refresh the Board tab");
    for (int i = 0; i < 4; i++) {
        usb_slot_t pad;
        if (!primary_pad(i, &pad, key) || strcmp(key, target) || !pad_reset_allowed(&pad)) continue;
        uint32_t status = 0;
        shell_reset_state();
        if (!shell_present(NULL) || shell_version() < 3 || !shell_cmd(SH_STATUS, 0, &status) ||
            (status >> 24) != PADLAYOUT_MENU_CORE) break;
        result = usb_setup_basics(i);
        snprintf(msg, sizeof msg, "%s", result == USB_SAVE_OK ? "Reset to directions, A and B" :
                 result == USB_SAVE_NOT_LIVE ? "Reset saved. Reconnect the pad to apply it." : "Reset failed. Layout unchanged.");
        break;
    }
    ops_session_end();
    return send_result(req, result != USB_SAVE_FAILED, msg, -1);
}

static esp_err_t h_usb(httpd_req_t *req)
{
    if (!s_response) return send_result(req, false, "web response memory unavailable", -1);
    usb_response_t *b = &s_response->usb;
    const usb_info_t *u = usb_info();
    static const char *stn[] = {"no_block", "idle", "enumerating", "ready", "failed"};
    char what[120], log[2200];
    json_str(what, sizeof what, u->what);
    json_str(log, sizeof log, u->log);
    usb_errlog_text(b->el, sizeof b->el);
    json_str(b->elj, sizeof b->elj, b->el);
    /* inputs not in use and connected devices (receiver roles): docs/USB.md "Not in use" */
    usb_issue_t is[8];
    usb_dev_t dv[8];
    int ni = usb_issues(is, 8), nd = usb_devices(dv, 8);
    size_t L = (size_t)snprintf(b->iss, sizeof b->iss, "[");
    for (int i = 0; i < ni && L < sizeof b->iss; i++) {
        char nm[80];
        json_str(nm, sizeof nm, is[i].name);
        L += (size_t)snprintf(b->iss + L, sizeof b->iss - L, "%s{\"name\":%s,\"vid\":%u,\"pid\":%u,\"port\":%u,\"kind\":\"%s\",\"reason\":%u,\"text\":\"%s\"}",
                              i ? "," : "", nm, is[i].vid, is[i].pid, is[i].port,
                              is[i].kind == USB_KIND_KEYBOARD ? "keyboard" : is[i].kind == USB_KIND_MOUSE ? "mouse" : is[i].kind ? "gamepad" : "device",
                              is[i].reason, usb_issue_text(is[i].reason));
    }
    if (L < sizeof b->iss) snprintf(b->iss + L, sizeof b->iss - L, "]");
    L = (size_t)snprintf(b->devs, sizeof b->devs, "[");
    for (int i = 0; i < nd && L < sizeof b->devs; i++) {
        char nm[80];
        json_str(nm, sizeof nm, dv[i].name);
        L += (size_t)snprintf(b->devs + L, sizeof b->devs - L, "%s{\"name\":%s,\"vid\":%u,\"pid\":%u,\"port\":%u,\"adv\":%u,\"active\":%u,\"roles\":%u}",
                              i ? "," : "", nm, dv[i].vid, dv[i].pid, dv[i].port, dv[i].adv, dv[i].active, dv[i].roles);
    }
    if (L < sizeof b->devs) snprintf(b->devs + L, sizeof b->devs - L, "]");
    if (b->iss[strlen(b->iss) - 1] != ']' || b->devs[strlen(b->devs) - 1] != ']') { /* cannot happen with 8 entries; never send broken JSON */
        snprintf(b->iss, sizeof b->iss, "[]");
        snprintf(b->devs, sizeof b->devs, "[]");
    }
    L = 1;
    b->pads[0] = '[';
    for (int i = 0; i < 4; ++i) {
        usb_slot_t pad;
        char key[24], name[200];
        if (!primary_pad(i, &pad, key)) continue;
        json_str(name, sizeof name, pad.name);
        int len = snprintf(b->pads + L, sizeof b->pads - L,
                           "%s{\"key\":\"%s\",\"name\":%s,\"player\":%u,\"layout\":\"%s\",\"reset\":%s}",
                           L == 1 ? "" : ",", key, name, pad.player + 1,
                           pad.layout == PADLAYOUT_CORE ? "Core override" : pad.custom ? "Custom" : "Automatic",
                           pad_reset_allowed(&pad) ? "true" : "false");
        if (len < 0 || (size_t)len + 2 > sizeof b->pads - L) { L = 1; break; }
        L += len;
    }
    strcpy(b->pads + L, "]");
    snprintf(b->js, sizeof b->js,
             "{\"ok\":true,\"state\":\"%s\",\"device\":%s,\"vid\":%u,\"pid\":%u,\"speed\":\"%s\","
             "\"endpoint\":%u,\"interval_ms\":%u,\"reports\":%u,\"errors\":%lu,\"retries\":%lu,\"watchdog\":%lu,\"attempts\":%lu,"
             "\"control\":%s,\"pads\":%s,\"issues\":%s,\"devices\":%s,\"log\":%s,\"errlog\":%s}",
             stn[u->state], what, u->vid, u->pid, u->speed == USB_SPEED_LOW ? "low" : u->speed == USB_SPEED_FULL ? "full" : "none",
             u->ep, u->interval, u->reports, (unsigned long)u->errors, (unsigned long)u->retries, (unsigned long)u->watchdog,
             (unsigned long)u->attempts, usb_has_control() ? "true" : "false", b->pads, b->iss, b->devs, log, b->elj);
    return send_json(req, b->js);
}

/* Receiver roles from the web page: set=VVVVPPPP:R[,VVVVPPPP:R...] (hex IDs, R 0-7:
 * 1 pad, 2 keyboard, 4 mouse, 7 automatic). All are saved, then USB set-up starts
 * over once. Same stored setting as the console's "usb roles". */
/* Result with an explicit "saved" flag: the page keeps an unsaved choice
 * until the setting really is stored (Codex review of 6d95147). */
static esp_err_t send_link_result(httpd_req_t *req, bool ok, bool saved, const char *msg)
{
    char m[200], body[300];
    json_str(m, sizeof m, msg);
    snprintf(body, sizeof body, "{\"ok\":%s,\"saved\":%s,\"msg\":%s}", ok ? "true" : "false", saved ? "true" : "false", m);
    if (!ok) httpd_resp_set_status(req, "409 Conflict");
    return send_json(req, body);
}

/* POST /api/link?mode=auto|direct|usb[&restart=1]: saved; the JTAG path is
 * chosen at start-up, so restart=1 restarts the controller after replying
 * (only with the ops lock: busy -> saved, not restarted).
 * POST /api/link?check=direct: running on USB, test the direct wires. */
static esp_err_t h_link_post(httpd_req_t *req)
{
    if(journal_pending() || atomic_load(&job_phase)==RUNNING)return send_result(req,false,"Card operation pending",-1);
    char q[80], v[16], r[4] = "";
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK) return send_link_result(req, false, false, "mode or check missing");
    if (httpd_query_key_value(q, "check", v, sizeof v) == ESP_OK) {
        char msg[160];
        bool ok = link_check_direct(msg, sizeof msg);
        return send_link_result(req, ok, false, msg);
    }
    link_mode_t m;
    if (httpd_query_key_value(q, "mode", v, sizeof v) != ESP_OK || !link_mode_parse(v, &m))
        return send_link_result(req, false, false, "mode: auto, direct or usb");
    if (!link_set_mode(m)) return send_link_result(req, false, false, "could not save the setting");
    httpd_query_key_value(q, "restart", r, sizeof r);
    if (r[0] == '1') {
        if (!ops_try_hold(2000))
            return send_link_result(req, false, true, "Saved, but not restarted: the loader is busy (a load or flash write?). "
                                                      "Try Save and restart again in a moment.");
        send_link_result(req, true, true, "Saved; the controller restarts now (about 10 seconds)");
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
    }
    return send_link_result(req, true, true, m == link_status_mode() ? "Saved (already in use)" : "Saved: applies after a restart");
}

static esp_err_t h_usb_post(httpd_req_t *req)
{
    char q[200], v[160];
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK)
        return send_result(req, false, "set or reset missing", -1);
    if (!strncmp(q, "reset=", 6)) return h_pad_reset(req, q + 6);
    if (httpd_query_key_value(q, "set", v, sizeof v) != ESP_OK)
        return send_result(req, false, "set missing", -1);
    url_decode(v);
    struct { uint16_t vid, pid; uint8_t roles; } e[8];
    int n = 0;
    for (char *p = v; *p && n < 8;) {
        char *end;
        unsigned long id = strtoul(p, &end, 16);
        if (end - p != 8 || *end != ':' || end[1] < '0' || end[1] > '7' || (end[2] && end[2] != ','))
            return send_result(req, false, "set: expected VVVVPPPP:R[,...]", -1);
        e[n++] = (typeof(e[0])){(uint16_t)(id >> 16), (uint16_t)id, (uint8_t)(end[1] - '0')};
        p = end + 2 + (end[2] == ',');
    }
    if (!n) return send_result(req, false, "set: nothing to change", -1);
    char msg[120];
    if (!ops_session_begin(msg, sizeof msg)) return send_result(req, false, msg, -1);
    bool ok = true;
    for (int i = 0; i < n; i++) ok &= usb_set_roles(e[i].vid, e[i].pid, e[i].roles);
    usb_core_changed(); /* set-up starts over with the new roles */
    ops_session_end();
    return send_result(req, ok, ok ? "Saved: USB devices are being set up again" : "Could not save every setting", -1);
}

/* A game's save states are named after the ROM without its extension
 * (state.c paths), so a game is "<rom dir>/<name>.<any extension>": the
 * page gets "<rom dir>/<state file name>" from the list below. */
static bool same_game(const char *a, const char *b)
{
    const char *sa = strrchr(a, '/'), *sb = strrchr(b, '/');
    if (!sa || !sb || sa - a != sb - b || strncasecmp(a, b, sa - a)) return false;
    const char *da = strrchr(sa, '.'), *db = strrchr(sb, '.');
    size_t la = da ? (size_t)(da - sa) : strlen(sa), lb = db ? (size_t)(db - sb) : strlen(sb);
    return la == lb && !strncasecmp(sa, sb, la);
}

/* rom= from the query (decoded), else the last launched game */
static const char *states_rom(httpd_req_t *req)
{
    static char q[400], v[300];
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK && httpd_query_key_value(q, "rom", v, sizeof v) == ESP_OK) {
        url_decode(v);
        if (v[0] >= '0' && v[0] <= '1' && v[1] == ':' && strchr(v, '/')) return v;
    }
    return menu_last_rom();
}

static esp_err_t h_states(httpd_req_t *req)
{
    const char *rom = states_rom(req);
    const char *last = menu_last_rom();
    const char *b = strrchr(rom, '/');
    char nj[200], kj[600];
    bool running = menu_game_running() && last[0] && same_game(rom, last);
    json_str(nj, sizeof nj, b ? b + 1 : rom);
    json_str(kj, sizeof kj, rom);
    size_t o = snprintf(s_json, sizeof s_json, "{\"ok\":true,\"rom\":%s,\"key\":%s,\"running\":%s,\"slots\":[", nj, kj,
                        running ? "true" : "false");
    char msg[160] = "";
    bool ok = true;
    if (rom[0]) {
        state_slot_t sl[STATE_SLOTS];
        ok = state_scan(rom, sl, msg, sizeof msg);
        for (int i = 0; ok && i < STATE_SLOTS; i++) {
            char age[32] = "", fn[120], fj[260];
            state_age(sl[i].time, age, sizeof age);
            state_file_name(rom, i, fn, sizeof fn);
            json_str(fj, sizeof fj, fn);
            o += snprintf(s_json + o, sizeof s_json - o, "%s{\"slot\":%d,\"used\":%s,\"time\":%lld,\"age\":\"%s\",\"file\":%s}",
                          i ? "," : "", i, sl[i].used ? "true" : "false", (long long)sl[i].time, age, fj);
        }
    }
    if (!ok) return send_result(req, false, msg, -1);
    snprintf(s_json + o, sizeof s_json - o, "]}");
    return send_json(req, s_json);
}

/* POST /api/states/N/play?rom=KEY[&core=ID]: start the game the state was
 * saved from and load the state (the TV browser's select). Two or more
 * stored cores open its file type and no core= given: the reply lists them
 * ("choose") and nothing starts. */
static esp_err_t state_play(httpd_req_t *req, int slot)
{
    char msg[200], rom[260];
    static char q[400];
    char v[8];
    int want = -1;
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK && httpd_query_key_value(q, "core", v, sizeof v) == ESP_OK)
        want = atoi(v);
    const char *key = states_rom(req);
    if (!key[0]) return send_result(req, false, "no game given", slot);
    int made_by = -1;
    if (!state_rom_path(key, slot, rom, sizeof rom, &made_by, msg, sizeof msg)) return send_result(req, false, msg, slot);
    int ids[8], nc = storage_cores_for(rom, ids, 8);
    if (want < 0 && made_by >= 0) { /* the header names the hardware core: the one stored core known to be it */
        int m = -1, nm = 0;
        for (int i = 0; i < nc; i++)
            if (storage_hwid(ids[i]) == made_by) m = ids[i], nm++;
        if (nm == 1) want = m;
    }
    const char *dot = strrchr(rom, '.');
    if (!nc) {
        snprintf(msg, sizeof msg, "no stored core opens %s files", dot ? dot : "these");
        return send_result(req, false, msg, slot);
    }
    if (want < 0 && nc > 1) { /* ask, never guess */
        size_t o = snprintf(s_json, sizeof s_json, "{\"ok\":false,\"msg\":\"more than one core opens %s files: choose one\",\"choose\":[",
                            dot ? dot : "these");
        for (int i = 0; i < nc; i++) {
            core_header_t h;
            char nj[160];
            if (!storage_header(ids[i], &h)) continue;
            json_str(nj, sizeof nj, h.name);
            o += snprintf(s_json + o, sizeof s_json - o, "%s{\"id\":%d,\"name\":%s}", i ? "," : "", ids[i], nj);
        }
        snprintf(s_json + o, sizeof s_json - o, "]}");
        return send_json(req, s_json);
    }
    if (want < 0) want = ids[0];
    bool claims = false;
    for (int i = 0; i < nc; i++) claims |= ids[i] == want;
    if (!claims) {
        snprintf(msg, sizeof msg, "core %d does not open %s files", want, dot ? dot : "these");
        return send_result(req, false, msg, slot);
    }
    bool ok = menu_play(want, rom, slot, msg, sizeof msg);
    printf("web: play %s slot %d in core %d: %s\n", rom, slot, want, msg);
    return send_result(req, ok, msg, slot);
}

static esp_err_t h_state_action(httpd_req_t *req)
{
    /* /api/states/<slot>/<save|load|play> */
    const char *p = req->uri + strlen("/api/states/");
    char *end;
    long slot = strtol(p, &end, 10);
    if (end == p || *end != '/' || slot < 0 || slot >= STATE_SLOTS) return send_result(req, false, "bad slot", -1);
    char act[12];
    snprintf(act, sizeof act, "%.*s", (int)strcspn(end + 1, "?"), end + 1);
    if (!strcmp(act, "play")) return state_play(req, (int)slot);
    bool save = !strcmp(act, "save");
    if (!save && strcmp(act, "load")) return send_result(req, false, "unknown action", (int)slot);
    if (save && slot == STATE_AUTO) return send_result(req, false, "Auto is written by Save & exit: save to slot 1-4", 0);
    char msg[160];
    bool ok = menu_state_op(save, (int)slot, msg, sizeof msg);
    printf("web: %s\n", msg);
    return send_result(req, ok, msg, (int)slot);
}

typedef struct {
    httpd_req_t *req;
    const char *cd;
    size_t sent;
} dl_t;

static bool send_chunk(void *vctx, const uint8_t *d, size_t len)
{
    dl_t *c = vctx;
    if (!c->sent) { /* headers only once there is a file to send */
        httpd_resp_set_type(c->req, "application/octet-stream");
        httpd_resp_set_hdr(c->req, "Content-Disposition", c->cd);
        httpd_resp_set_hdr(c->req, "Cache-Control", "no-store");
    }
    c->sent += len;
    return httpd_resp_send_chunk(c->req, (const char *)d, len) == ESP_OK;
}

/* /api/gameopt?rom=PATH: a ROM's per-game options (docs/CORE_PROTOCOL.md
 * "Core options"), for every stored core that opens the file.
 *   GET: per core: id, name, the options (from the descriptor kept at its
 *        last launch) with their values for this ROM; "unknown" when the
 *        core has not run yet (no descriptor) or its hardware id is not known.
 *   POST &core=ID, body "Label=Value" lines: saved (only the core's own
 *        per-game labels and values; Auto lines dropped); empty body: every
 *        option back to Auto (the file deleted). */
static bool gameopt_rom(httpd_req_t *req, char *rom, size_t n, int *core)
{
    static char q[400];
    char v[8];
    rom[0] = 0;
    if (core) *core = -1;
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK || httpd_query_key_value(q, "rom", rom, n) != ESP_OK) return false;
    url_decode(rom);
    if (core && httpd_query_key_value(q, "core", v, sizeof v) == ESP_OK) *core = atoi(v);
    return rom[0] >= '0' && rom[0] <= '1' && rom[1] == ':' && strchr(rom, '/');
}

static esp_err_t h_gameopt_get(httpd_req_t *req)
{
    static char rom[300];
    if (!gameopt_rom(req, rom, sizeof rom, NULL)) return send_result(req, false, "rom= missing or not a card path", -1);
    int ids[8], nc = storage_cores_for(rom, ids, 8);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (httpd_resp_send_chunk(req, "{\"ok\":true,\"cores\":[", HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
    for (int c = 0; c < nc; c++) {
        static TL_SCRATCH coreopt_t o[COREOPT_MAX];
        static uint8_t d[STORAGE_DESC_LEN];
        static char text[512], one[1400], nj[160], msg[160];
        core_header_t h;
        if (!storage_header(ids[c], &h)) continue;
        json_str(nj, sizeof nj, h.name);
        int hw = storage_hwid(ids[c]);
        int n = storage_desc_get(ids[c], d) ? coreopt_parse(d, sizeof d, o, COREOPT_MAX, NULL) : -1;
        bool known = n >= 0 && hw >= 0, read = false;
        if (known && coreopt_game_count(o, n)) {
            read = card_gameopt_read(rom, hw, text, sizeof text, msg, sizeof msg);
            if (read) coreopt_game_apply(o, n, text);
        }
        size_t k = snprintf(one, sizeof one, "%s{\"id\":%d,\"name\":%s,\"known\":%s,\"options\":[", c ? "," : "", ids[c], nj,
                            known ? "true" : "false");
        bool first = true;
        for (int i = 0; known && i < n; i++) {
            if (!o[i].game) continue;
            char lj[60];
            json_str(lj, sizeof lj, o[i].label);
            k += snprintf(one + k, sizeof one - k, "%s{\"label\":%s,\"cur\":%d,\"values\":[", first ? "" : ",", lj, o[i].cur);
            first = false;
            for (int v = 0; v < o[i].nval; v++) {
                char vj[24];
                json_str(vj, sizeof vj, o[i].val[v]);
                k += snprintf(one + k, sizeof one - k, "%s%s", v ? "," : "", vj);
            }
            k += snprintf(one + k, sizeof one - k, "]}");
        }
        snprintf(one + k, sizeof one - k, "],\"read\":%s}", read || !known ? "true" : "false");
        if (httpd_resp_send_chunk(req, one, HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_send_chunk(req, "]}", HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t h_gameopt_post(httpd_req_t *req)
{
    static char rom[300], body[512], text[512];
    int id;
    if (!gameopt_rom(req, rom, sizeof rom, &id) || id < 0) return send_result(req, false, "rom= and core= needed", -1);
    if (req->content_len >= sizeof body) return send_result(req, false, "too long", -1);
    size_t got = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, body + got, req->content_len - got);
        if (r <= 0) return send_result(req, false, "upload interrupted", -1);
        got += r;
    }
    body[got] = 0;
    int ids[8], nc = storage_cores_for(rom, ids, 8);
    bool claims = false;
    for (int i = 0; i < nc; i++) claims |= ids[i] == id;
    if (!claims) return send_result(req, false, "that core does not open this file", -1);
    static TL_SCRATCH coreopt_t o[COREOPT_MAX];
    static uint8_t d[STORAGE_DESC_LEN];
    int hw = storage_hwid(id);
    int n = storage_desc_get(id, d) ? coreopt_parse(d, sizeof d, o, COREOPT_MAX, NULL) : -1;
    if (n < 0 || hw < 0) return send_result(req, false, "start a game in this core once first (its options are not known yet)", -1);
    coreopt_game_apply(o, n, body); /* only its own labels and values */
    coreopt_game_text(o, n, text, sizeof text);
    char msg[200];
    bool ok = card_gameopt_write(rom, hw, text, msg, sizeof msg);
    return send_result(req, ok, ok ? (text[0] ? "saved for this game (used from its next start)" : "all on Auto") : msg, id);
}

/* GET /api/card/folders[?refresh=1]: the ROM folders (files a stored core opens) */
static esp_err_t h_card_folders(httpd_req_t *req)
{
    static char q[64], v[8];
    bool refresh = httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK && httpd_query_key_value(q, "refresh", v, sizeof v) == ESP_OK &&
                   v[0] == '1';
    const char *list;
    char msg[160];
    int n = rominfo_folders(&list, refresh, msg, sizeof msg);
    if (n < 0) return send_result(req, false, msg, -1);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (httpd_resp_send_chunk(req, "{\"ok\":true,\"folders\":[", HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
    bool first = true;
    for (const char *p = list, *e; *p && (e = strchr(p, '\n')); p = e + 1) {
        static char d[300], dj[620], one[640];
        snprintf(d, sizeof d, "%.*s", (int)(e - p), p);
        json_str(dj, sizeof dj, d);
        snprintf(one, sizeof one, "%s%s", first ? "" : ",", dj);
        first = false;
        if (httpd_resp_send_chunk(req, one, HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_send_chunk(req, "]}", HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(req, NULL, 0);
}

/* GET /api/states/index[?refresh=1]: every game with save states on the
 * card, by platform (the core that made them) then game (full ROM path) -
 * the TV browser's groups (state_index_copy, kept across browsing) */
static esp_err_t h_state_index(httpd_req_t *req)
{
    static char q[64], v[8];
    bool refresh = httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK && httpd_query_key_value(q, "refresh", v, sizeof v) == ESP_OK &&
                   v[0] == '1';
    static state_game_t *g; /* one request at a time (httpd's single task) */
    static int cap;
    char msg[160];
    int n = state_index_copy(&g, &cap, refresh, msg, sizeof msg);
    if (n < 0) return send_result(req, false, msg, -1);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (httpd_resp_send_chunk(req, "{\"ok\":true,\"platforms\":[", HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
    static int plat[32];
    int np = 0;
    for (int i = 0; i < n; i++) {
        int k = 0;
        while (k < np && plat[k] != g[i].core) k++;
        if (k == np && np < 32) plat[np++] = g[i].core;
    }
    for (int p = 0; p < np; p++) {
        static char one[1400], nm[48], nj[100], kj[620], tj[200]; /* static: the httpd stack is 8 KB */
        state_core_name(plat[p], nm, sizeof nm);
        json_str(nj, sizeof nj, nm);
        snprintf(one, sizeof one, "%s{\"core\":%d,\"name\":%s,\"games\":[", p ? "," : "", plat[p], nj);
        if (httpd_resp_send_chunk(req, one, HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
        bool first = true;
        for (int i = 0; i < n; i++) {
            if (g[i].core != plat[p]) continue;
            static char key[320];
            if (g[i].rom[0]) snprintf(key, sizeof key, "%s/%s", g[i].dir, g[i].rom);
            else snprintf(key, sizeof key, "%s/%s.S0", g[i].dir, g[i].stem);
            json_str(kj, sizeof kj, key);
            json_str(tj, sizeof tj, g[i].title);
            int states = 0;
            for (int sl = 0; sl < STATE_SLOTS; sl++) states += g[i].used >> sl & 1;
            char age[32] = "";
            state_age(g[i].newest, age, sizeof age);
            snprintf(one, sizeof one, "%s{\"key\":%s,\"title\":%s,\"states\":%d,\"newest\":%lld,\"age\":\"%s\"}", first ? "" : ",", kj, tj,
                     states, (long long)g[i].newest, age);
            first = false;
            if (httpd_resp_send_chunk(req, one, HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
        }
        if (httpd_resp_send_chunk(req, "]}", HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_send_chunk(req, "]}", HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t h_state_file(httpd_req_t *req)
{
    /* /api/states/<slot>/file */
    const char *p = req->uri + strlen("/api/states/");
    char *end;
    long slot = strtol(p, &end, 10);
    if (!strncmp(p, "index", 5) && (!p[5] || p[5] == '?')) return h_state_index(req);
    if (end == p || strncmp(end, "/file", 5) || (end[5] && end[5] != '?') || slot < 0 || slot >= STATE_SLOTS)
        return send_result(req, false, "bad slot", -1);
    const char *rom = states_rom(req);
    if (!rom[0]) return send_result(req, false, "no game launched from the menu", (int)slot);
    static char fn[120], cd[200];
    state_file_name(rom, (int)slot, fn, sizeof fn);
    for (char *c = fn; *c; c++)
        if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20) *c = '_';
    snprintf(cd, sizeof cd, "attachment; filename=\"%s\"", fn);
    dl_t ctx = {.req = req, .cd = cd};
    char msg[160];
    bool ok = state_file_read(rom, (int)slot, send_chunk, &ctx, msg, sizeof msg);
    if (ok) return httpd_resp_send_chunk(req, NULL, 0);
    if (ctx.sent) return ESP_FAIL; /* cut off mid-file: drop the connection */
    return send_result(req, false, msg, (int)slot);
}

/* A compact record per read; default is the longest completed request.
 * slot=0..15 reads the bounded ring. Diagnostics do not overwrite records. */
/* No menu lock or FPGA access. This route must survive a failed menu start. */
static esp_err_t startup_report(httpd_req_t *req)
{
    const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    esp_ota_img_states_t state;
    bool known = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK;
    const char *stage = startup.stage;
    snprintf(s_json, sizeof s_json,
        "{\"healthy\":%s,\"ota_pending\":%s,\"link_initialized\":%s,\"menu_created\":%s,"
        "\"storage_ready\":%s,\"menu_stage\":\"%s\",\"polls\":%u,\"completed\":%u,"
        "\"free_before_menu\":%u,\"largest_before_menu\":%u,"
        "\"internal_free\":%u,\"internal_min\":%u,\"internal_largest\":%u,\"psram_free\":%u}",
        startup_healthy(&startup) ? "true" : "false",
        !known ? "null" : state == ESP_OTA_IMG_PENDING_VERIFY ? "true" : "false",
        startup.link_ready ? "true" : "false", startup.menu_created ? "true" : "false",
        startup.storage_ready ? "true" : "false", stage ? stage : "boot", atomic_load(&startup.polls), atomic_load(&startup.completed),
        atomic_load(&startup.free_before_menu), atomic_load(&startup.largest_before_menu),
        (unsigned)heap_caps_get_free_size(caps), (unsigned)heap_caps_get_minimum_free_size(caps),
        (unsigned)heap_caps_get_largest_free_block(caps), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return send_json(req, s_json);
}

static esp_err_t h_diagnostics(httpd_req_t *req)
{
    char exit_query[40], exit_value[4];
    if (req->method == HTTP_POST) {
        if (httpd_req_get_url_query_str(req, exit_query, sizeof exit_query) != ESP_OK ||
            strcmp(exit_query, "reset=1")) return send_result(req, false, "expected reset=1", -1);
        ops_lock_reset();
        menu_window_reset();
        return send_result(req, true, "timing window reset", -1);
    }
    if (httpd_req_get_url_query_str(req, exit_query, sizeof exit_query) == ESP_OK &&
        !strcmp(exit_query, "locks=1")) {
        ops_lock_times(s_json, sizeof s_json);
        return send_json(req, s_json);
    }
    if (httpd_req_get_url_query_str(req, exit_query, sizeof exit_query) == ESP_OK &&
        httpd_query_key_value(exit_query, "ui", exit_value, sizeof exit_value) == ESP_OK &&
        !strcmp(exit_value, "1")) {
        char js[384];
        menu_ui_times(js, sizeof js);
        return send_json(req, js);
    }
    if (httpd_req_get_url_query_str(req, exit_query, sizeof exit_query) == ESP_OK &&
        httpd_query_key_value(exit_query, "exit", exit_value, sizeof exit_value) == ESP_OK &&
        !strcmp(exit_value, "1")) {
        char js[256];
        menu_return_times(js, sizeof js);
        return send_json(req, js);
    }
    if (!s_trace) return send_json(req, "{\"ok\":false,\"msg\":\"trace allocation failed\"}");
    char query[40], value[12];
    const web_trace_t *t = &s_trace->longest;
    if (httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK &&
        httpd_query_key_value(query, "slot", value, sizeof value) == ESP_OK) {
        char *end; long slot = strtol(value, &end, 10);
        if (!value[0] || *end || slot < 0 || slot >= WEB_TRACE_N)
            return send_result(req, false, "slot must be 0..15", -1);
        t = &s_trace->ring[slot];
    }
    char path[140], js[768];
    json_str(path, sizeof path, t->path);
    snprintf(js, sizeof js,
        "{\"ok\":true,\"requests\":%lu,\"seq\":%lu,\"path\":%s,\"start_us\":%lld,"
        "\"total_us\":%lld,\"send_us\":%lld,\"max_send_us\":%lld,\"bytes\":%lu,"
        "\"send_calls\":%lu,\"result\":%d,\"send_errno\":%d,\"free_start\":%lu,"
        "\"largest_start\":%lu,\"largest_min\":%lu,\"rssi\":%d,\"uptime_us\":%lld}",
        (unsigned long)s_trace->count, (unsigned long)t->seq, path, (long long)t->start_us,
        (long long)t->total_us, (long long)t->send_us, (long long)t->max_send_us,
        (unsigned long)t->bytes, (unsigned long)t->calls, t->result, t->send_errno,
        (unsigned long)t->free_start, (unsigned long)t->largest_start,
        (unsigned long)t->largest_min, t->rssi, (long long)esp_timer_get_time());
    return send_json(req, js);
}

/* S3 firmware over Wi-Fi.
 * GET  /api/firmware: running version and slot, whether an update slot exists.
 * POST /api/firmware: body = the application image (build/tangloader.bin).
 * It is written to the other OTA slot and checked by ESP-IDF (image and
 * SHA-256) before it is made the boot slot; the S3 then restarts into it.
 * A new image that does not come up (crash before it marks itself good) is
 * rolled back by the bootloader. Only a tangloader image for this chip is
 * accepted. The FPGA, the cores and the card are not touched. */
static esp_err_t h_firmware(httpd_req_t *req)
{
    const esp_partition_t *run = esp_ota_get_running_partition(), *next = esp_ota_get_next_update_partition(NULL);
    const esp_app_desc_t *me = esp_app_get_description();
    if (req->method == HTTP_GET) {
        char js[256];
        snprintf(js, sizeof js, "{\"ok\":true,\"version\":\"%s\",\"built\":\"%s %s\",\"running\":\"%s\",\"next\":\"%s\",\"ota\":%s}",
                 me->version, me->date, me->time, run ? run->label : "?", next ? next->label : "",
                 next ? "true" : "false");
        return send_json(req, js);
    }
    if(journal_pending() || atomic_load(&job_phase)==RUNNING)return send_result(req,false,"Card operation pending",-1);
    if (!next) return send_result(req, false, "this board has no update slot yet: flash it once over USB", -1);
    if (req->content_len < 4096 || req->content_len > next->size) return send_result(req, false, "bad firmware size", -1);
    static char buf[4096];
    const size_t need = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
    size_t left = req->content_len, fill = 0;
    esp_ota_handle_t h = 0;
    bool begun = false;
    const char *err = NULL;
    int64_t t0 = esp_timer_get_time();
    while (left && !err) {
        int r = httpd_req_recv(req, buf + fill, (left < sizeof buf - fill) ? left : sizeof buf - fill);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) { err = "upload interrupted"; break; }
        left -= r, fill += r;
        if (!begun) {
            if (fill < need && left) continue; /* the header first, whole */
            const esp_image_header_t *ih = (const void *)buf;
            const esp_app_desc_t *d = (const void *)(buf + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
            if (fill < need || ih->magic != ESP_IMAGE_HEADER_MAGIC || d->magic_word != ESP_APP_DESC_MAGIC_WORD)
                err = "not an ESP32 application image (use build/tangloader.bin)";
            else if (ih->chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID) err = "image is for another chip"; /* the running build's target */
            else if (strncmp(d->project_name, me->project_name, sizeof d->project_name)) err = "not a tangLoader image";
            else if (esp_ota_begin(next, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) err = "cannot start the update";
            else begun = true;
            if (err) break;
        }
        if (fill == sizeof buf || !left) {
            if (esp_ota_write(h, buf, fill) != ESP_OK) err = "flash write failed";
            fill = 0;
        }
    }
    if (err) {
        if (begun) esp_ota_abort(h);
        printf("firmware: update refused: %s\n", err);
        return send_result(req, false, err, -1);
    }
    esp_err_t e = esp_ota_end(h);
    if (e != ESP_OK) {
        printf("firmware: image check failed: %s\n", esp_err_to_name(e));
        return send_result(req, false, e == ESP_ERR_OTA_VALIDATE_FAILED ? "image check failed (damaged upload)" : "update could not be finished", -1);
    }
    if (esp_ota_set_boot_partition(next) != ESP_OK) return send_result(req, false, "cannot select the new image", -1);
    char msg[120];
    snprintf(msg, sizeof msg, "firmware written to %s (%u bytes, %.1f s): restarting", next->label,
             (unsigned)req->content_len, (esp_timer_get_time() - t0) / 1e6);
    printf("firmware: %s\n", msg);
    send_result(req, true, msg, -1);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}

/* All routes pass this boundary before a handler reads a body or touches
 * storage/JTAG. Fixed Host allowlist also rejects arbitrary DNS names
 * rebound to the device. HTTP is still for a trusted LAN only. */
#include "web_recovery.inc"
#include "inspect.inc"

#include "dos_main.h"
static esp_err_t h_guarded(httpd_req_t *req)
{
    char host[80], origin[96], site[32], token[8], ip[16] = "";
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    if (netif && esp_netif_get_ip_info(netif, &info) == ESP_OK)
        snprintf(ip, sizeof ip, IPSTR, IP2STR(&info.ip));
    bool has_origin = httpd_req_get_hdr_value_len(req, "Origin") != 0;
    bool has_site = httpd_req_get_hdr_value_len(req, "Sec-Fetch-Site") != 0;
    bool writes = req->method != HTTP_GET && req->method != HTTP_HEAD;
    bool valid = httpd_req_get_hdr_value_str(req, "Host", host, sizeof host) == ESP_OK &&
        (!has_origin || httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof origin) == ESP_OK) &&
        (!has_site || httpd_req_get_hdr_value_str(req, "Sec-Fetch-Site", site, sizeof site) == ESP_OK) &&
        (!writes || httpd_req_get_hdr_value_str(req, "X-TangLoader", token, sizeof token) == ESP_OK);
    if (!valid || !webguard_allow(host, ip, net_hostname(), has_origin ? origin : NULL,
                                 has_site ? site : NULL, writes, writes ? token : NULL)) {
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_hdr(req, "Connection", "close");
        send_json(req, "{\"ok\":false,\"msg\":\"Request rejected: use the loader page or X-TangLoader: 1 from a trusted LAN client\"}");
        return ESP_FAIL; /* discard unread bodies; never reuse this connection */
    }
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    const httpd_uri_t *route = req->user_ctx;
    if (route->handler == h_diagnostics && req->method == HTTP_GET &&
        !strcmp(req->uri, "/api/diagnostics?startup=1")) return startup_report(req);
    if (!startup.menu_created && route->handler != h_firmware) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_hdr(req, "Connection", "close");
        startup_report(req);
        return ESP_FAIL;
    }
    if(route->handler==recovery_page ||
       (route->handler==h_index && silent_offer((unsigned)(esp_timer_get_time()/1000))))
        return recovery_page(req);
    bool diagnostic = route->handler == h_diagnostics;
    if (!lease_web_begin()) {
        httpd_resp_set_status(req,"409 Conflict");
        httpd_resp_set_hdr(req,"Connection","close");
        send_json(req,"{\"ok\":false,\"msg\":\"Exit Linux on the device first\"}");
        return ESP_FAIL;
    }
    if (!diagnostic) trace_begin(req->uri);
    httpd_sess_set_send_override(req->handle, httpd_req_to_sockfd(req), trace_send);
    bool changing_core = route->handler == h_upload || route->handler == h_core_action;
    esp_err_t result;
    if (changing_core && !dos_try_begin()) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_hdr(req, "Connection", "close");
        send_result(req,false,"DOS launch in progress. Try again.",-1);
        result = ESP_FAIL;
    } else {
        result = route->handler(req);
        if (changing_core) dos_end();
    }
    lease_web_end();
    if (!diagnostic) trace_finish(result);
    return result;
}

static esp_err_t h_screenshot(httpd_req_t *req)
{
    uint8_t *image;
    size_t size;
    char msg[120];
    if (!menu_screenshot(&image, &size, msg, sizeof msg))
        return send_result(req, false, msg, -1);
    httpd_resp_set_type(req, "image/bmp");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=game.bmp");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, (const char *)image, size);
    free(image);
    return err;
}

void web_start(void)
{
    s_boot_id = esp_random();
    s_response = heap_caps_calloc(1, sizeof *s_response, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_trace = heap_caps_calloc(1, sizeof *s_trace, MALLOC_CAP_SPIRAM);
    httpd_handle_t server = NULL;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 12288;
    cfg.max_uri_handlers = 48;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.recv_wait_timeout = 15;
    cfg.send_wait_timeout = 15;
    if (httpd_start(&server, &cfg) != ESP_OK) {
        printf("web: server failed to start\n");
        return;
    }
    static const httpd_uri_t uris[] = {
        {.uri="/api/sd-job",.method=HTTP_GET,.handler=h_sd_status},
        {.uri="/api/sd-tools",.method=HTTP_POST,.handler=h_tools},
        {.uri="/api/partition",.method=HTTP_POST,.handler=h_partition},
        {.uri="/api/linux-layout",.method=HTTP_GET,.handler=h_linux_layout},
        {.uri="/linux-check",.method=HTTP_GET,.handler=manual_page},
        {.uri="/linux-check",.method=HTTP_POST,.handler=manual_page},
        {.uri="/api/linux-recovery",.method=HTTP_POST,.handler=recovery_page},
        {.uri = "/", .method = HTTP_GET, .handler = h_index},
        {.uri = "/appearance.js", .method = HTTP_GET, .handler = h_appearance},
        {.uri = "/api/hostname", .method = HTTP_POST, .handler = h_hostname},
        {.uri = "/api/state", .method = HTTP_GET, .handler = h_state},
        {.uri = "/api/cores", .method = HTTP_GET, .handler = h_cores},
        {.uri = "/api/cores", .method = HTTP_POST, .handler = h_upload},
        {.uri = "/api/cores/*", .method = HTTP_POST, .handler = h_core_action},
        {.uri = "/api/reload", .method = HTTP_POST, .handler = h_reload},
        {.uri = "/api/screenshot", .method = HTTP_POST, .handler = h_screenshot},
        {.uri = "/api/play", .method = HTTP_POST, .handler = h_play},
        {.uri = "/api/jtag", .method = HTTP_POST, .handler = h_jtag},
        {.uri = "/api/shell", .method = HTTP_GET, .handler = h_shell},
        {.uri = "/api/creg", .method = HTTP_GET, .handler = h_creg},
        {.uri = "/api/card", .method = HTTP_GET, .handler = h_card},
        {.uri = "/api/card/file", .method = HTTP_GET, .handler = h_card_file},
        {.uri = "/api/card/file", .method = HTTP_POST, .handler = h_card_file_put},
        {.uri = "/api/card/file", .method = HTTP_DELETE, .handler = h_card_file_delete},
        {.uri = "/api/card/crc", .method = HTTP_GET, .handler = h_card_crc},
        {.uri = "/api/card/folders", .method = HTTP_GET, .handler = h_card_folders},
        {.uri = "/api/gameopt", .method = HTTP_GET, .handler = h_gameopt_get},
        {.uri = "/api/gameopt", .method = HTTP_POST, .handler = h_gameopt_post},
        {.uri = "/api/menu", .method = HTTP_GET, .handler = h_menu_get},
        {.uri = "/api/usb", .method = HTTP_GET, .handler = h_usb},
        {.uri = "/api/usb", .method = HTTP_POST, .handler = h_usb_post},
        {.uri = "/api/link", .method = HTTP_POST, .handler = h_link_post},
        {.uri = "/api/volume", .method = HTTP_GET, .handler = h_volume},
        {.uri = "/api/volume", .method = HTTP_POST, .handler = h_volume},
        {.uri = "/api/firmware", .method = HTTP_GET, .handler = h_firmware},
        {.uri = "/api/diagnostics", .method = HTTP_POST, .handler = h_diagnostics},
        {.uri = "/api/diagnostics", .method = HTTP_GET, .handler = h_diagnostics},
        {.uri = "/api/firmware", .method = HTTP_POST, .handler = h_firmware},
        {.uri = "/api/menu", .method = HTTP_POST, .handler = h_menu_post},
        {.uri = "/api/states", .method = HTTP_GET, .handler = h_states},
        {.uri = "/api/states/*", .method = HTTP_POST, .handler = h_state_action},
        {.uri = "/api/states/*", .method = HTTP_GET, .handler = h_state_file},
    };
    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) {
        httpd_uri_t guarded = uris[i];
        guarded.handler = h_guarded;
        guarded.user_ctx = (void *)&uris[i];
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &guarded));
    }
    startup.web_ready = s_response != NULL;
}
