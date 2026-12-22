#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "usb/usb_host.h"

/* USB transport for main/jtag.h (jtag_usb_backend; BL616 bl616/usb_jtag, docs/USB_JTAG.md).
 * Sessions are opened and closed by link.c; the bench hooks (abort, inject,
 * send_async, queue_attach_idle) serve experiments/p4_usbhost and tools/usbjtag_test.c. */
bool usbjtag_open(usb_device_handle_t dev); /* interface 0 already claimed */
bool usbjtag_wrong_signature(void); /* last open received a complete foreign PING reply */
void usbjtag_open_info(uint32_t info[6]); /* INFO from the handshake of the open session */
void usbjtag_close(void);
bool usbjtag_flush(void);                   /* send queued ops, wait for the reply */
bool usbjtag_ok(void);                      /* false after any failed batch (sticky) */
void usbjtag_clear_error(void);
void usbjtag_abort_after(uint32_t batches); /* bench: esp_restart() mid-operation */
void usbjtag_set_pipeline(bool on);         /* two capture-free batches in flight (default on) */
void usbjtag_set_accel(bool on);            /* offer the BL616 shell/SD ops via jtag_accel() (default on) */

typedef struct {
    uint32_t batches, bytes_out;
    int64_t us_total, us_max;
} usbjtag_stats_t;
void usbjtag_stats(usbjtag_stats_t *st);
void usbjtag_stats_reset(void);

bool usbjtag_ping(uint32_t *uptime_ms);
/* version, buffer, delay, cycles per us, attached | releases << 8, uptime ms */
bool usbjtag_info(uint32_t info[6]);
bool usbjtag_nops(int n);                   /* one batch of n NOPs (link throughput) */
/* One shell command run on the BL616, busy polling included. */
bool usbjtag_shell_cmd(uint8_t op, uint32_t arg, uint32_t *resp, uint32_t *polls);
/* Ask the BL616 to re-attach at full speed (true) or high speed; it drops
 * off the bus ~20 ms after the reply and comes back. */
bool usbjtag_request_speed(bool full_speed);
/* BL616 counters since the last call (v5): batches, OUT callbacks, run time us,
 * replies that waited for the IN endpoint, reserved. */
bool usbjtag_device_stats(uint32_t st[5]);

/* Line ownership (v7): 0 released, 1 attached, 2 unknown. */
int usbjtag_lines_state(void);
bool usbjtag_desync(void);                      /* a reply may be out of step until the next session */
int usbjtag_abandoned(void);                    /* transfers the USB stack never handed back */
void usbjtag_port_reset(void);                 /* root port off: BL616 releases on the reset */
void usbjtag_port_power_restore(void);         /* client task, no device open: port on again */
void usbjtag_inject(int mode);                 /* bench: 1 link failed, 2 + RELEASE batch fails */
void usbjtag_send_async(void);                 /* bench: send queued ops, do not wait */
void usbjtag_queue_attach_idle(int idles);     /* bench: ATTACH, idles x 65535 clocks, ATTACH */
