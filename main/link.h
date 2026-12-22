#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Which path reaches the FPGA's JTAG (ROADMAP V2 integration plan):
 *   direct: the controller's GPIOs wired to the Nano's TP2-TP5 (V1),
 *   usb:    the Nano's BL616 running bl616/usb_jtag, over the USB host port.
 * The setting is stored in NVS and applies on restart; the transport chosen at
 * start-up stays fixed while running.
 *   Auto:   a passive probe + IDCODE over the direct pins first (no USB host
 *           is started when they answer, so the S3 keeps its USB console and
 *           boots without the handoff delay); otherwise the USB host starts
 *           after the Partner handoff delay and the bridge, confirmed by INFO,
 *           is used. Once a bridge has been seen the direct path is never
 *           tried: its ownership of the lines may be unknown.
 *   Direct: no USB host; the V1 probe/attach/release sequence.
 *   USB:    the direct pins stay released; the Board tab shows a missing
 *           bridge and it reconnects when it appears. */
typedef enum { LINK_MODE_AUTO = 0, LINK_MODE_DIRECT = 1, LINK_MODE_USB = 2 } link_mode_t;

void link_init(void); /* after nvs_flash_init() and ops_init() */
link_mode_t link_mode(void);
bool link_set_mode(link_mode_t m); /* saved; applies on restart */
const char *link_mode_name(link_mode_t m);
bool link_mode_parse(const char *s, link_mode_t *m);

/* Bus gate for ops.c, called with the ops lock held: true when the active
 * transport may be used now. force skips the direct probe (V1 behavior); it
 * cannot make a missing USB bridge usable. */
bool link_ready(bool force, char *msg, size_t n);
/* Bumped whenever the USB bridge appears or goes: cached readiness ends. */
uint32_t link_generation(void);

typedef struct {
    link_mode_t mode;   /* configured */
    const char *active; /* "direct", "usb" or "none" (still looking) */
    char state[96];     /* e.g. "USB bridge ready (high speed)" */
    char reason[128];   /* why the other path is not used / what is missing */
} link_status_t;
void link_status(link_status_t *st);
link_mode_t link_status_mode(void); /* the mode this run started with */
/* Recent link events, oldest first, one per line ("<uptime s> <text>"):
 * controller reset reason, bridge disconnects, BL616 restarts. */
const char *link_events(void);
const char *link_hint(void);          /* troubleshooting text for the current state, "" if none */
bool link_bridge_offered(void);       /* a USB bridge was seen this boot while the direct wires are in use */
/* Direct path: every IDCODE read reports here; the page shows verified,
 * unverified (selected, nothing read yet) or no_response. */
void link_direct_sample(uint32_t idcode);
const char *link_direct_verified(void); /* verified, unverified, no_response, lines_busy */
void link_direct_lines_busy(void);    /* the probe found the direct lines driven */
bool link_usb_up(void);               /* a USB bridge session is ready now */
/* Running on USB: test the direct wires (passive probe + IDCODE, bridge lines
 * released, ops lock held). msg says what was found. */
bool link_check_direct(char *msg, size_t n);
