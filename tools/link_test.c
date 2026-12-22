/* Real main/link.c with a simulated USB host, bridge and direct wires (Codex
 * review of 18ca51f): Auto keeps its first path, disconnects survive event
 * bursts and are matched to the open device, readiness is published only for
 * the current session and a compatible bridge.
 * cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -fsanitize=address,undefined
 *    -I tools/stubs_link -I tools/stubs -I main tools/link_test.c -o /tmp/link_test */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "esp_timer.h"
#include "../main/link.c"

startup_t startup;
bool lease_web_begin(void) { return true; }
void lease_web_end(void) {}
bool lease_active(void) { return false; }
uint32_t test_notified;
int test_nvs_u8 = -1;

/* ---- simulated world ---- */
static struct {
    bool direct_ok;            /* the wires answer the IDCODE */
    uint32_t proto;            /* bridge INFO version */
    bool foreign;
    bool info_fails;           /* usbjtag_open: no INFO */
    bool gone_during_open;     /* the bridge disappears while it is being opened */
    int opened, closed_dev, released_if, sessions_open, sessions_closed;
    uint16_t vid, pid;
} w = { .proto = 7, .vid = 0x1209, .pid = 0x0001 };
static int lock_depth;

/* direct path */
bool probe_lines(bool verbose) { (void)verbose; return true; }
static int idcode_reads;
uint32_t gw_idcode(void) { idcode_reads++; return w.direct_ok ? GW2AR18_IDCODE : 0xFFFFFFFFu; }
static const jtag_backend_t *selected;
void jtag_select(const jtag_backend_t *b) { selected = b; }
const jtag_backend_t *jtag_backend(void) { return selected; }
static int lines_state; /* usbjtag: 0 released */
int usbjtag_lines_state(void) { return lines_state; }
static bool desync;
bool usbjtag_desync(void) { return desync; }
void jtag_attach(void) {}
void jtag_reset(void) {}
void jtag_release(void) {}
const jtag_backend_t jtag_direct_backend = { .name = "direct" }, jtag_usb_backend = { .name = "usb" };
/* ops lock */
void ops_link_lock(void) { assert(lock_depth == 0); lock_depth++; }
void ops_link_unlock(void) { assert(lock_depth == 1); lock_depth--; }
/* USB transport */
static usb_device_handle_t open_dev;
static void deliver_gone(usb_device_handle_t d)
{
    usb_host_client_event_msg_t m = { .event = USB_HOST_CLIENT_EVENT_DEV_GONE };
    m.dev_gone.dev_hdl = d;
    client_cb(&m, NULL);
}
bool usbjtag_open(usb_device_handle_t d)
{
    assert(lock_depth == 1);
    if (w.gone_during_open) deliver_gone(d); /* the client task runs while this one waits */
    if (w.info_fails || w.foreign) return false;
    w.sessions_open++;
    return true;
}
bool usbjtag_wrong_signature(void) { return w.foreign; }
void usbjtag_open_info(uint32_t info[6]) { memset(info, 0, 24); info[0] = w.proto; info[5] = 1000; }
void usbjtag_close(void) { w.sessions_closed++; }
void usbjtag_port_power_restore(void) {}
/* USB host */
static usb_device_desc_t desc;
esp_err_t usb_host_install(const usb_host_config_t *c) { (void)c; return ESP_OK; }
esp_err_t usb_host_lib_handle_events(int t, uint32_t *f) { (void)t; (void)f; return ESP_OK; }
esp_err_t usb_host_device_free_all(void) { return ESP_OK; }
esp_err_t usb_host_client_register(const usb_host_client_config_t *c, usb_host_client_handle_t *h) { (void)c; *h = (void *)1; return ESP_OK; }
esp_err_t usb_host_client_handle_events(usb_host_client_handle_t h, int t) { (void)h; (void)t; return ESP_OK; }
esp_err_t usb_host_device_open(usb_host_client_handle_t c, uint8_t a, usb_device_handle_t *d)
{ (void)c; w.opened++; *d = (usb_device_handle_t)(uintptr_t)(0x100 + a); open_dev = *d; return ESP_OK; }
esp_err_t usb_host_device_close(usb_host_client_handle_t c, usb_device_handle_t d) { (void)c; (void)d; w.closed_dev++; return ESP_OK; }
esp_err_t usb_host_get_device_descriptor(usb_device_handle_t d, const usb_device_desc_t **dd)
{ (void)d; desc.idVendor = w.vid; desc.idProduct = w.pid; *dd = &desc; return ESP_OK; }
esp_err_t usb_host_device_info(usb_device_handle_t d, usb_device_info_t *i) { (void)d; i->speed = USB_SPEED_HIGH; return ESP_OK; }
esp_err_t usb_host_interface_claim(usb_host_client_handle_t c, usb_device_handle_t d, uint8_t i, uint8_t a) { (void)c; (void)d; (void)i; (void)a; return ESP_OK; }
esp_err_t usb_host_interface_release(usb_host_client_handle_t c, usb_device_handle_t d, uint8_t i) { (void)c; (void)d; (void)i; w.released_if++; return ESP_OK; }

static void new_device(uint8_t addr)
{
    usb_host_client_event_msg_t m = { .event = USB_HOST_CLIENT_EVENT_NEW_DEV };
    m.new_dev.address = addr;
    client_cb(&m, NULL);
}
static void step(void)
{
    uint32_t bits;
    xTaskNotifyWait(0, UINT32_MAX, &bits, 0);
    worker_step(bits);
}
static void reset_world(void)
{
    s_active = ACT_NONE; s_usb_up = s_bridge_seen = s_bridge_offered = false; s_dev = NULL; s_mode = LINK_MODE_AUTO;
    s_direct_seen = DV_UNVERIFIED; lines_state = 0; desync = false;
    test_notified = 0;
    w.direct_ok = w.info_fails = w.gone_during_open = false; w.proto = 7; w.vid = 0x1209; w.pid = 0x0001;
}

int main(void)
{
    /* No firmware confirmation from task creation or poll entry alone. */
    startup.storage_ready = startup.web_ready = startup.link_ready = true;
    assert(!startup_healthy(&startup));
    startup.menu_created = true;
    startup.polls++;
    assert(!startup_healthy(&startup));
    startup.completed++;
    assert(startup_healthy(&startup));
    startup.link_ready = false;
    assert(!startup_healthy(&startup));

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    reset_world();
    test_pc_connected = true;
    worker_task(NULL);
    assert(startup.link_ready && !s_client && !s_bridge_seen && strstr(s_state, "console"));
    test_pc_connected = false;
#endif
    /* A matching ID cannot override the interface or a failed handshake. */
    reset_world();
    link_init();
    config.in.type = 3;
    new_device(12); step();
    assert(!s_dev && !s_bridge_seen && !w.sessions_open);
    config.in.type = 2;
    w.foreign = true;
    new_device(13); step();
    assert(!s_dev && s_active == ACT_NONE && selected == &jtag_direct_backend);
    assert(!s_bridge_seen);
    w.foreign = false;
    w.info_fails = true;
    new_device(15); step();
    w.direct_ok = true;
    int before = idcode_reads;
    step();
    assert(s_bridge_seen && s_active == ACT_NONE && idcode_reads == before);
    w.info_fails = false;
    w.vid = 0xabcd; w.pid = 0x1122;
    new_device(14); step();
    assert(s_usb_up && s_active == ACT_USB);
    deliver_gone(s_dev); step();

    /* 1. Auto: wires silent, bridge appears -> USB, ready */
    reset_world();
    link_init();
    assert(s_active == ACT_NONE && selected == &jtag_direct_backend);
    new_device(1); step();
    assert(s_active == ACT_USB && s_usb_up && s_dev && selected == &jtag_usb_backend);
    char msg[80];
    assert(link_ready(false, msg, sizeof msg));

    /* 2. a burst: gone + new in one wake-up -> closed, then reopened */
    usb_device_handle_t old = s_dev;
    int so = w.sessions_open, sc = w.sessions_closed;
    deliver_gone(old); new_device(2);
    assert(!s_usb_up);                                 /* readiness ends at once */
    step();
    assert(w.sessions_closed == sc + 1 && w.sessions_open == so + 1 && s_dev && s_dev != old && s_usb_up);

    /* 3. a gone for a handle that is not open is ignored */
    sc = w.sessions_closed;
    deliver_gone((usb_device_handle_t)0x999); step();
    assert(w.sessions_closed == sc && s_dev);
    s_usb_up = true; /* the stand-in cleared it at once, as the real callback does */

    /* 4. the bridge goes away while it is being opened: never published */
    deliver_gone(s_dev); step();
    assert(!s_dev && !s_usb_up);
    w.gone_during_open = true;
    int rel = w.released_if, cl = w.closed_dev;
    sc = w.sessions_closed;
    new_device(3); step();
    assert(!s_dev && !s_usb_up && w.sessions_closed == sc + 1 && w.released_if == rel + 1 && w.closed_dev == cl + 1);
    assert(strstr(s_state, "went away"));
    w.gone_during_open = false;

    /* 5. too old a bridge: not ready, said so */
    w.proto = 6;
    new_device(4); step();
    assert(!s_dev && !s_usb_up && strstr(s_state, "too old"));
    w.proto = 7;

    /* 6. the handshake fails: not ready */
    w.info_fails = true;
    new_device(5); step();
    assert(!s_dev && !s_usb_up && strstr(s_state, "handshake"));
    w.info_fails = false;

    /* 7. Auto keeps its first path: the wires answer on a retry, a bridge
     *    arriving afterwards is not used until restart */
    reset_world();
    link_init();
    assert(s_active == ACT_NONE);
    w.direct_ok = true;
    step();                                           /* periodic retry: no events */
    assert(s_active == ACT_DIRECT && selected == &jtag_direct_backend);
    int op = w.sessions_open;
    new_device(6); step();
    assert(s_active == ACT_DIRECT && !s_dev && w.sessions_open == op + 1 && selected == &jtag_direct_backend);

    /* 8. Auto with the wires answering at start: no USB host at all */
    reset_world();
    w.direct_ok = true;
    link_init();
    assert(s_active == ACT_DIRECT);

    /* 9. "Check direct wires" while on USB: the USB transport stays selected */
    reset_world();
    link_init();
    new_device(7); step();
    assert(s_active == ACT_USB && s_usb_up && selected == &jtag_usb_backend);
    char m2[160];
    w.direct_ok = false;
    assert(!link_check_direct(m2, sizeof m2) && strstr(m2, "No FPGA response") && strstr(m2, "TP2-TP5") && selected == &jtag_usb_backend);
    w.direct_ok = true;
    assert(link_check_direct(m2, sizeof m2) && strstr(m2, "answer") && selected == &jtag_usb_backend);
    lines_state = 1;                                  /* bridge may be driving: refuse */
    assert(!link_check_direct(m2, sizeof m2) && strstr(m2, "Not checked") && selected == &jtag_usb_backend);
    lines_state = 0;
    assert(s_active == ACT_USB);                      /* nothing switched by a check */

    /* 10. bridge seen while direct is in use: offered to the page */
    reset_world();
    w.direct_ok = true;
    link_init();
    new_device(8); step();
    assert(s_active == ACT_DIRECT && link_bridge_offered() && strstr(link_hint(), "USB bridge was seen this boot"));

    /* 11. forced Direct: selected, not confirmed; a sample decides */
    reset_world();
    test_nvs_u8 = LINK_MODE_DIRECT;                   /* the saved setting */
    int reads = idcode_reads;
    link_init();
    test_nvs_u8 = -1;
    assert(s_active == ACT_DIRECT && !strcmp(link_direct_verified(), "unverified") && idcode_reads == reads);
    link_direct_sample(0xFFFFFFFFu);
    assert(!strcmp(link_direct_verified(), "no_response") && strstr(link_hint(), "TP2-TP5"));
    link_direct_sample(GW2AR18_IDCODE);
    assert(!strcmp(link_direct_verified(), "verified") && strstr(s_state, "answers"));
    /* lines found driven after that: no longer verified (Codex review of 6d95147) */
    link_direct_lines_busy();
    assert(!strcmp(link_direct_verified(), "lines_busy") && strstr(s_state, "driven") && strstr(link_hint(), "Unplug the PC"));
    link_direct_sample(GW2AR18_IDCODE);
    assert(!strcmp(link_direct_verified(), "verified"));

    /* 12. a lost USB session with unconfirmed ownership: passive probe only, no IDCODE */
    reset_world();
    link_init();
    new_device(9); step();
    assert(s_usb_up && link_usb_up());
    link_direct_lines_busy();                        /* not on direct: ignored */
    assert(strcmp(link_direct_verified(), "lines_busy"));
    deliver_gone(s_dev); step();                     /* bridge gone: ownership not confirmed */
    assert(!link_usb_up());
    w.direct_ok = true;
    reads = idcode_reads;
    assert(!link_check_direct(m2, sizeof m2) && strstr(m2, "Passive probe only") && idcode_reads == reads);
    /* a live session that is out of step: not checked at all */
    new_device(10); step();
    desync = true;
    assert(!link_check_direct(m2, sizeof m2) && strstr(m2, "Not checked") && idcode_reads == reads);
    desync = false;

    assert(lock_depth == 0);
    printf("PASS: forced Direct unverified until sampled, lines busy after verified; usb_up is the real flag; lost or out-of-step bridge: no IDCODE on the wires\n");
    printf("PASS: direct-wire check keeps USB selected and refuses while the bridge may drive; bridge offered\n");
    printf("PASS: Auto keeps its first path; burst gone+new; foreign gone ignored; gone during open not\n"
           "      published; old bridge and failed handshake not ready; direct at start skips USB\n");
    return 0;
}
