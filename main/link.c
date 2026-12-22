#include "startup.h"
#include "lease.h"
/* JTAG path selection and the USB bridge's life cycle (link.h). */
#include "link.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gowin.h"
#include "jtag.h"
#include "jtag_usb.h"
#include "nvs.h"
#include "ops.h"
#include "probe.h"
#include "usb/usb_host.h"
#include "usb/usb_helpers.h"
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#endif

/* The bridge is recognized by its interface shape and its PING/INFO
 * handshake ("TLB1"), not by its USB ID: any ID works. Release bridges use
 * 4A53:544C ("JS" "TL"); older bench bridges used 1209:0001. */
#define SIPEED_VID 0x0403 /* Partner in its FT2232 debugger mode */
/* Sipeed's Partner firmware hands off to our app at 0x40000 only when no USB
 * host is active at its power-up (bench runs 3-4): the host starts this long
 * after the controller's own power-up (same rail). Proven at 3 s on the P4
 * bench from cold; warm restarts find the bridge already running. */
#define HOST_START_MS 3000
/* INFO version: 7 = line ownership atomic with bus reset (bl616/usb_jtag v7) */
#define MIN_BRIDGE_PROTOCOL 7

static link_mode_t s_mode;
static enum { ACT_NONE, ACT_DIRECT, ACT_USB } s_active;
static volatile bool s_usb_up, s_bridge_seen;
static volatile bool s_bridge_offered; /* a bridge appeared while this run uses the direct wires */
/* Direct path: selected is not the same as confirmed (Codex review of 963bcec). */
static enum { DV_UNVERIFIED, DV_OK, DV_NO_RESPONSE, DV_BUSY } s_direct_seen;
static volatile uint32_t s_gen;
static char s_state[96] = "starting", s_reason[128] = "";
static usb_host_client_handle_t s_client;
static usb_device_handle_t s_dev;

/* Self-capture for intermittent faults (a freeze with a pad on the hub,
 * 2026-12-09, cause open: supply or pad logic): bridge disconnects, BL616
 * restarts (its uptime went backwards = the Nano lost power or reset) and the
 * controller's own reset reason, newest last, for the Board tab. */
static char s_log[400];
static uint32_t s_disconnects, s_bl616_restarts, s_bl_up_ms;
static int64_t s_bl_up_at;
static void note(const char *fmt, ...)
{
    char line[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    printf("link: %s\n", line);
    size_t need = strlen(line) + 12, have = strlen(s_log);
    while (have && have + need >= sizeof s_log) { /* drop the oldest line */
        char *nl = strchr(s_log, '\n');
        if (!nl) { s_log[0] = 0; break; }
        memmove(s_log, nl + 1, strlen(nl + 1) + 1);
        have = strlen(s_log);
    }
    snprintf(s_log + have, sizeof s_log - have, "%llds %s\n", (long long)(esp_timer_get_time() / 1000000), line);
}

static const char *reset_reason(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "CRASH (panic)";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "WATCHDOG";
    case ESP_RST_BROWNOUT: return "BROWNOUT (supply dipped)";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    default: return "other";
    }
}
/* Device events reach the worker as task-notification bits, which cannot be
 * dropped the way a full queue drops a message (Codex review of 18ca51f).
 * Only the bridge is ever kept open, so only its DEV_GONE arrives; the handle
 * is checked anyway, and the gone counter lets an open in progress notice a
 * disconnect that happened meanwhile. */
static TaskHandle_t s_worker;
static volatile uint8_t s_new_addr;
static volatile usb_device_handle_t s_gone_hdl;
static volatile uint32_t s_gone_count;
#define N_NEW 1u
#define N_GONE 2u

/* ---- settings ---- */

const char *link_mode_name(link_mode_t m) { return m == LINK_MODE_DIRECT ? "direct" : m == LINK_MODE_USB ? "usb" : "auto"; }

bool link_mode_parse(const char *s, link_mode_t *m)
{
    if (!strcmp(s, "auto")) *m = LINK_MODE_AUTO;
    else if (!strcmp(s, "direct")) *m = LINK_MODE_DIRECT;
    else if (!strcmp(s, "usb")) *m = LINK_MODE_USB;
    else return false;
    return true;
}

static link_mode_t load_mode(void)
{
    nvs_handle_t h;
    uint8_t v = LINK_MODE_AUTO;
    if (nvs_open("tl", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "jtag_mode", &v);
        nvs_close(h);
    }
    return v <= LINK_MODE_USB ? (link_mode_t)v : LINK_MODE_AUTO;
}

link_mode_t link_mode(void) { return load_mode(); }

static bool set_mode_inner(link_mode_t m)
{
    nvs_handle_t h;
    if (nvs_open("tl", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_u8(h, "jtag_mode", (uint8_t)m) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

bool link_set_mode(link_mode_t m)
{
    if (!lease_web_begin()) return false;
    bool ok=set_mode_inner(m);
    lease_web_end();
    return ok;
}

/* ---- status ---- */

uint32_t link_generation(void) { return s_gen; }
link_mode_t link_status_mode(void) { return s_mode; }

const char *link_events(void) { return s_log; }
bool link_bridge_offered(void) { return s_bridge_offered; }

void link_direct_sample(uint32_t idcode)
{
    if (s_active != ACT_DIRECT) return;
    s_direct_seen = idcode == GW2AR18_IDCODE ? DV_OK : DV_NO_RESPONSE;
    snprintf(s_state, sizeof s_state, "%s",
             s_direct_seen == DV_OK ? "direct JTAG: FPGA answers" : "direct JTAG: no FPGA response");
}

/* The passive probe found the direct lines driven: nothing was read, so an
 * earlier "verified" no longer stands (Codex review of 6d95147). */
void link_direct_lines_busy(void)
{
    if (s_active != ACT_DIRECT) return;
    s_direct_seen = DV_BUSY;
    snprintf(s_state, sizeof s_state, "direct JTAG: lines driven by something else");
}

const char *link_direct_verified(void)
{
    return s_direct_seen == DV_OK ? "verified" : s_direct_seen == DV_NO_RESPONSE ? "no_response"
         : s_direct_seen == DV_BUSY ? "lines_busy" : "unverified";
}

bool link_usb_up(void) { return s_usb_up; }

/* Troubleshooting line for the Board tab: what to check for the state now. */
const char *link_hint(void)
{
    if (s_active == ACT_DIRECT) {
        if (s_direct_seen == DV_NO_RESPONSE)
            return "No FPGA response on the direct wires. Check the Nano's power and the TP2-TP5 connections.";
        if (s_direct_seen == DV_BUSY)
            return "Something drives the direct JTAG lines: usually the Nano on a PC's USB (Sipeed debugger), or the "
                   "BL616 bridge in use. Unplug the PC or set the mode to USB.";
        return s_bridge_offered ? "A USB bridge was seen this boot. Direct wires win in Auto; choose USB to use the cable instead."
                                : "";
    }
    if (strstr(s_state, "Sipeed debugger"))
        return "The Nano's BL616 started in Sipeed's debugger mode because the USB host was active at its power-up. "
               "Power everything off and on together (one supply), or reflash bl616/usb_jtag.";
    if (strstr(s_state, "too old")) return "Install the current bl616/usb_jtag on the Nano's BL616 (docs/USB_JTAG.md).";
    if (s_active == ACT_USB && !s_usb_up)
        return "Check the cable from the controller's USB host port to the Nano's USB-C, that bl616/usb_jtag is "
               "installed on the Nano, and that both boards share one supply. If wires go to TP2-TP5, use "
               "\"Check direct wires\".";
    if (s_active == ACT_NONE)
        return "No path yet: no answer on the direct wires and no USB bridge. Check the wiring or the USB cable.";
    return "";
}

/* While running on USB: are the direct wires connected and answering? Run
 * with the ops lock, the bridge's lines released, the same passive probe and
 * IDCODE as at start-up; the USB transport stays selected afterwards. */
bool link_check_direct(char *msg, size_t n)
{
    if (s_active == ACT_DIRECT) {
        snprintf(msg, n, "The direct wires are already in use.");
        return true;
    }
    ops_link_lock();
    if (lease_active()) {
        ops_link_unlock();
        snprintf(msg,n,"Exit Linux on the device first");
        return false;
    }
    const jtag_backend_t *was = jtag_backend();
    /* Driving the direct pins needs the bridge's lines confirmed released: a
     * live session that reports them released. A bridge that was seen and is
     * now gone (or out of step) may still hold them: passive probe only. */
    bool confirmed = s_usb_up && usbjtag_lines_state() == 0 && !usbjtag_desync();
    bool uncertain = s_bridge_seen && !confirmed;
    bool ok = false;
    if (s_usb_up && !confirmed) {
        snprintf(msg, n, "Not checked: the USB bridge may still be driving the lines; try again in a moment.");
    } else {
        jtag_select(&jtag_direct_backend);
        bool clear = probe_lines(false);
        if (!clear) {
            snprintf(msg, n, "Something drives the direct JTAG lines (the BL616?): not attaching.");
        } else if (uncertain) {
            snprintf(msg, n, "Passive probe only: the lines look free, but the USB bridge's ownership is not "
                             "confirmed, so no IDCODE was read. Reconnect the bridge or restart, then check again.");
        } else {
            jtag_attach();
            jtag_reset();
            uint32_t id = gw_idcode();
            jtag_release();
            ok = id == GW2AR18_IDCODE;
            snprintf(msg, n, ok ? "Direct wires answer (IDCODE %08lX): they can be used instead of USB."
                                : "No FPGA response on the direct wires (IDCODE %08lX). Check the Nano's power and the "
                                  "TP2-TP5 connections.",
                     (unsigned long)id);
        }
        jtag_select(was);
    }
    note("direct wire check: %s", ok ? "answered" : "no");
    ops_link_unlock();
    return ok;
}

void link_status(link_status_t *st)
{
    st->mode = s_mode;
    st->active = s_active == ACT_DIRECT ? "direct" : s_active == ACT_USB ? "usb" : "none";
    snprintf(st->state, sizeof st->state, "%s", s_state);
    snprintf(st->reason, sizeof st->reason, "%s", s_reason);
}

bool link_ready(bool force, char *msg, size_t n)
{
    if (s_active == ACT_DIRECT) {
        if (force) return true;
        if (probe_lines(false)) return true;
        printf("JTAG lines look driven (BL616 active?). Not attaching; 'force' overrides.\n");
        if (msg) snprintf(msg, n, "JTAG lines are driven by something else (Nano on PC USB?)");
        return false;
    }
    if (s_active == ACT_USB && s_usb_up) return true;
    if (msg) snprintf(msg, n, "%s", s_active == ACT_USB ? "USB bridge not connected" : "looking for the FPGA (USB bridge or direct wires)");
    return false;
}

/* ---- direct check: passive probe, then the FPGA's IDCODE ---- */

static bool direct_answers(void)
{
    jtag_select(&jtag_direct_backend);
    if (!probe_lines(false)) return false;
    jtag_attach();
    jtag_reset();
    uint32_t id = gw_idcode();
    jtag_release();
    return id == GW2AR18_IDCODE;
}

/* ---- USB host ---- */

static void client_cb(const usb_host_client_event_msg_t *m, void *arg)
{
    if (m->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
        s_new_addr = m->new_dev.address;
        xTaskNotify(s_worker, N_NEW, eSetBits);
    } else if (m->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
        s_usb_up = false; /* at once: operations in flight fail fast */
        s_gen++;
        s_gone_hdl = m->dev_gone.dev_hdl;
        s_gone_count++;
        xTaskNotify(s_worker, N_GONE, eSetBits);
    }
}

static void host_task(void *arg)
{
    for (;;) {
        uint32_t flags;
        usb_host_lib_handle_events(portMAX_DELAY, &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
    }
}

/* Runs the client's events (and with them every transfer callback); never
 * blocks on anything else, so a transfer always completes. */
static void client_task(void *arg)
{
    usb_host_client_config_t cc = {
        .is_synchronous = false,
        .max_num_event_msg = 8,
        .async = { .client_event_callback = client_cb, .callback_arg = NULL },
    };
    if (usb_host_client_register(&cc, &s_client) != ESP_OK) {
        snprintf(s_state, sizeof s_state, "USB host client failed");
        vTaskDelete(NULL);
    }
    startup.link_ready = true;
    for (;;) usb_host_client_handle_events(s_client, portMAX_DELAY);
}

static void set_active_usb(void)
{
    if (s_active == ACT_USB) return;
    jtag_select(&jtag_usb_backend);
    s_active = ACT_USB;
    snprintf(s_reason, sizeof s_reason, "%s", s_mode == LINK_MODE_AUTO ? "direct wires did not answer; USB bridge found" : "");
}

static void drop_device(usb_device_handle_t dev, bool claimed)
{
    if (claimed) usb_host_interface_release(s_client, dev, 0);
    usb_host_device_close(s_client, dev);
}

/* Interface 0 is vendor-specific with bulk OUT 0x01 and bulk IN 0x82: only
 * such a device is ever sent the bridge handshake. */
static bool bridge_shape(usb_device_handle_t dev)
{
    const usb_config_desc_t *cfg;
    if (usb_host_get_active_config_descriptor(dev, &cfg) != ESP_OK || !cfg) return false;
    int off = 0;
    const usb_intf_desc_t *in = usb_parse_interface_descriptor(cfg, 0, 0, &off);
    if (!in || in->bInterfaceClass != USB_CLASS_VENDOR_SPEC || in->bNumEndpoints != 2) return false;
    int o1 = 0, o2 = 0;
    const usb_ep_desc_t *out = usb_parse_endpoint_descriptor_by_address(cfg, 0, 0, 0x01, &o1);
    const usb_ep_desc_t *inp = usb_parse_endpoint_descriptor_by_address(cfg, 0, 0, 0x82, &o2);
    return out && inp && USB_EP_DESC_GET_XFERTYPE(out) == USB_TRANSFER_TYPE_BULK &&
           USB_EP_DESC_GET_XFERTYPE(inp) == USB_TRANSFER_TYPE_BULK;
}

static void open_device(uint8_t addr)
{
    uint32_t gone0 = s_gone_count; /* a disconnect from here on cancels this open */
    usb_device_handle_t dev;
    if (usb_host_device_open(s_client, addr, &dev) != ESP_OK) return;
    const usb_device_desc_t *dd;
    usb_device_info_t info;
    if (usb_host_get_device_descriptor(dev, &dd) != ESP_OK ||
        usb_host_device_info(dev, &info) != ESP_OK) {
        drop_device(dev, false);
        return;
    }
    if (!bridge_shape(dev)) {
        if (dd->idVendor == SIPEED_VID)
            snprintf(s_state, sizeof s_state, "Nano is in Sipeed debugger mode (USB host started too early?)");
        else
            snprintf(s_state, sizeof s_state, "USB device %04x:%04x is not the tangLoader bridge", dd->idVendor, dd->idProduct);
        drop_device(dev, false);
        return;
    }
    if (usb_host_interface_claim(s_client, dev, 0, 0) != ESP_OK) {
        s_bridge_seen = true; /* unknown ownership: keep direct pins released */
        snprintf(s_state, sizeof s_state, "USB bridge: interface claim failed");
        drop_device(dev, false);
        return;
    }
    uint32_t binfo[6] = {0};
    ops_link_lock();
    bool ok = usbjtag_open(dev);
    if (ok) usbjtag_open_info(binfo);
    bool compatible = ok && binfo[0] >= MIN_BRIDGE_PROTOCOL;
    bool current = compatible && s_gone_count == gone0;
    /* A descriptor match is only a candidate. PING/INFO never drive the
     * pins. A known bridge, even an old one, inhibits automatic direct
     * probing until restart. Preserve that guard across a later disconnect. */
    if (ok || !usbjtag_wrong_signature()) s_bridge_seen = true;
    if (s_active == ACT_DIRECT) {
        if (ok) usbjtag_close();
        if (current && !s_bridge_offered) {
            s_bridge_offered = true;
            note("USB bridge found, but this run uses the direct wires; restart to choose again");
        }
        ops_link_unlock();
        drop_device(dev, true);
        return;
    }
    if (current) {
        set_active_usb();
        s_dev = dev;
        s_gen++;
        s_usb_up = true;
    } else if (ok) {
        usbjtag_close();
    }
    ops_link_unlock();
    if (!current) {
        snprintf(s_state, sizeof s_state, "%s",
                 !ok ? "USB device did not answer the bridge handshake"
                     : !compatible ? "USB bridge firmware too old (update bl616/usb_jtag)"
                                   : "USB bridge went away while opening; waiting for it");
        if (ok && !compatible) note("bridge protocol %lu < %d", (unsigned long)binfo[0], MIN_BRIDGE_PROTOCOL);
        drop_device(dev, true);
        return;
    }
    int64_t now = esp_timer_get_time() / 1000;
    if (s_bl_up_at && binfo[5] + 2000 < s_bl_up_ms + (uint32_t)(now - s_bl_up_at)) {
        s_bl616_restarts++;
        note("BL616 restarted (up %lu ms): the Nano lost power or reset", (unsigned long)binfo[5]);
    }
    s_bl_up_ms = binfo[5];
    s_bl_up_at = now;
    snprintf(s_state, sizeof s_state, "USB bridge ready (%s speed, %04x:%04x)",
             info.speed == USB_SPEED_HIGH ? "high" : "full", dd->idVendor, dd->idProduct);
    printf("link: %s\n", s_state);
}

static void close_device(void)
{
    s_usb_up = false;
    if (!s_dev) return;
    s_disconnects++;
    note("USB bridge disconnected (%lu so far)", (unsigned long)s_disconnects);
    ops_link_lock(); /* nothing else uses the transport while it closes */
    usbjtag_close();
    usb_device_handle_t dev = s_dev;
    s_dev = NULL;
    ops_link_unlock();
    drop_device(dev, true);
    snprintf(s_state, sizeof s_state, "USB bridge disconnected; waiting for it");
    printf("link: %s\n", s_state);
}

/* One round of the worker: device events, then (Auto, nothing chosen, no
 * bridge yet) another try of the direct wires. */
static void worker_step(uint32_t bits)
{
    if ((bits & N_GONE) && s_dev && s_gone_hdl == s_dev) close_device();
    if ((bits & N_NEW) && !s_dev) open_device(s_new_addr);
    if (!s_dev) usbjtag_port_power_restore(); /* after a transport port reset */
    if (!bits && s_mode == LINK_MODE_AUTO && s_active == ACT_NONE && !s_bridge_seen) {
        ops_link_lock();
        if (!s_bridge_seen && s_active == ACT_NONE && direct_answers()) {
            s_active = ACT_DIRECT;
            s_direct_seen = DV_OK;
            snprintf(s_state, sizeof s_state, "direct JTAG: FPGA answers");
            snprintf(s_reason, sizeof s_reason, "direct wires answered (USB host also running; restart to drop it)");
        }
        ops_link_unlock();
    }
}

/* Opens and closes bridge sessions (they need the ops lock); also retries the
 * direct path in Auto until a bridge has been seen. */
static void worker_task(void *arg)
{
    int64_t start = esp_timer_get_time() / 1000;
    if (start < HOST_START_MS) vTaskDelay(pdMS_TO_TICKS(HOST_START_MS - start));
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    /* The S3 console and host share a PHY. Keep the console for this boot
     * when a PC is sending USB frames. A power supply alone sends none. */
    if (usb_serial_jtag_is_connected()) {
        snprintf(s_state, sizeof s_state, "USB console connected; restart with the Nano for USB-JTAG");
        snprintf(s_reason, sizeof s_reason, "PC connected at startup");
        note("%s", s_state);
        startup.link_ready = true;
        vTaskDelete(NULL);
        return;
    }
#endif
    usb_host_config_t hc = { .intr_flags = ESP_INTR_FLAG_LEVEL1 };
    esp_err_t e = usb_host_install(&hc);
    if (e != ESP_OK) {
        snprintf(s_state, sizeof s_state, "USB host failed to start (%s)", esp_err_to_name(e));
        vTaskDelete(NULL);
    }
    snprintf(s_state, sizeof s_state, "USB host on; waiting for the bridge");
    if (xTaskCreate(host_task, "usbhost", 4096, NULL, 6, NULL) != pdPASS ||
        xTaskCreate(client_task, "usbclient", 4096, NULL, 5, NULL) != pdPASS) {
        snprintf(s_state, sizeof s_state, "USB host task creation failed");
        vTaskDelete(NULL);
        return;
    }
    for (;;) {
        uint32_t bits = 0;
        xTaskNotifyWait(0, UINT32_MAX, &bits, pdMS_TO_TICKS(5000));
        worker_step(bits);
    }
}

void link_init(void)
{
    note("controller start: %s", reset_reason());
    s_mode = load_mode();
    if (s_mode != LINK_MODE_USB) {
        jtag_select(&jtag_direct_backend);
        bool answered = s_mode != LINK_MODE_DIRECT && direct_answers();
        if (s_mode == LINK_MODE_DIRECT || answered) {
            s_active = ACT_DIRECT;
            s_direct_seen = answered ? DV_OK : DV_UNVERIFIED;
            snprintf(s_state, sizeof s_state, "%s", answered ? "direct JTAG: FPGA answers" : "direct JTAG: not verified yet");
            snprintf(s_reason, sizeof s_reason, "%s",
                     s_mode == LINK_MODE_DIRECT ? "mode set to direct: no USB host" : "direct wires answered: no USB host started");
            printf("link: %s (%s)\n", s_state, s_reason);
            startup.link_ready = true;
            return; /* no USB host: on the S3 its port stays the USB console */
        }
        snprintf(s_reason, sizeof s_reason, "direct wires did not answer; looking for the USB bridge");
    } else {
        jtag_select(&jtag_usb_backend); /* direct pins stay released */
        s_active = ACT_USB;
        snprintf(s_reason, sizeof s_reason, "mode set to USB: direct pins released");
    }
    snprintf(s_state, sizeof s_state, "starting the USB host");
    printf("link: %s; %s\n", s_state, s_reason);
    if (xTaskCreate(worker_task, "link", 4096, NULL, 4, &s_worker) != pdPASS)
        snprintf(s_state, sizeof s_state, "USB link task creation failed");
}
