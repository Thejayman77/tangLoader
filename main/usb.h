#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* USB input: MCU side of fabric/usb (docs/USB.md). Call usb_service() inside an
 * ops session while a core with shell v3 + USB block is running. */

/* normalised pad word (fabric output, core_info[31:16] on the menu core) */
enum {
    USB_PAD_UP = 0, USB_PAD_DOWN, USB_PAD_LEFT, USB_PAD_RIGHT,
    USB_PAD_A, USB_PAD_B, USB_PAD_X, USB_PAD_Y,
    USB_PAD_L, USB_PAD_R, USB_PAD_SELECT, USB_PAD_START,
    USB_PAD_L2, USB_PAD_R2, USB_PAD_HOME, USB_PAD_SPARE,
};

typedef enum { USB_SPEED_NONE, USB_SPEED_LOW, USB_SPEED_FULL } usb_speed_t;
typedef enum { USB_ST_NOBLOCK, USB_ST_IDLE, USB_ST_ENUM, USB_ST_READY, USB_ST_FAILED } usb_state_t;

/* Poll errors, per slot and second, kept for diagnosing dropouts (slot 0xFF:
 * the engine watchdog). Newest at (errlog_total - 1) % USB_ERRLOG. */
#define USB_ERRLOG 32
typedef struct {
    uint32_t t_ms;       /* since the S3 started */
    uint8_t slot, addr, count, code; /* code: last error (STALL, timeout, CRC, bad PID) */
} usb_err_t;

typedef struct {
    usb_state_t state;
    usb_speed_t speed;
    uint16_t vid, pid;
    uint8_t dev_class, addr, mps0, ep, interval, report_len;
    char what[96];       /* input devices, e.g. "keyboard 046D:C52B, gamepad 0955:7214" */
    uint32_t attempts, fails;
    uint32_t retries;    /* transactions retried after a timeout/CRC error */
    uint8_t reports;     /* fabric report counter (wraps) */
    uint32_t errors;     /* poll errors (timeouts, CRC, STALL) since this core started */
    uint32_t watchdog;   /* engine watchdog resets since this core started */
    usb_err_t errlog[USB_ERRLOG];
    uint32_t errlog_total;
    char log[1024];      /* recent enumeration log */
} usb_info_t;

bool usb_service(bool (*yield_ports)(void));           /* attach / enumerate / detach; true when ready */
void usb_core_changed(void);      /* a core was loaded: the block restarted */
const usb_info_t *usb_info(void);
/* Persistent allowed roles per receiver VID:PID: 1 pad, 2 keyboard, 4 mouse, 7 all.
 * Set inside an ops session; takes effect on the next USB setup/retry. */
bool usb_set_roles(uint16_t vid, uint16_t pid, uint8_t roles);
uint8_t usb_get_roles(uint16_t vid, uint16_t pid);
int usb_errlog_text(char *out, size_t n); /* the error log, oldest first, one line each */

/* Connected input that is not in use (docs/USB.md "Not in use"): the Controllers screens and the web
 * page list these, so a dead pad or keyboard always has a visible reason. */
enum {
    USB_ISS_FULL = 1, /* every poll slot is taken (by pads and keyboards: a mouse gives way to those) */
    USB_ISS_YIELDED,  /* a mouse that gave its slot to a pad or keyboard */
    USB_ISS_SETUP,    /* set-up keeps failing; retried while connected */
    USB_ISS_LOWSPEED, /* a low-speed device behind the hub: not supported yet */
    USB_ISS_NESTED,   /* a hub behind the hub: not supported */
    USB_ISS_UNUSABLE, /* set up, but nothing on it is a gamepad, keyboard or boot mouse */
};
typedef struct {
    uint16_t vid, pid;  /* 0 when the device was never read (USB_ISS_SETUP, _LOWSPEED) */
    uint8_t kind;       /* USB_KIND_* (usbclass.h) of the interface left out; 0 the whole device */
    uint8_t reason;     /* USB_ISS_* */
    uint8_t port;       /* hub port, 0 the root port */
    char name[32];      /* product string, or "" */
} usb_issue_t;
int usb_issues(usb_issue_t *out, int max);  /* how many, at most 'max' */
const char *usb_issue_text(int reason);     /* "all 4 USB input slots are in use", ... */
bool usb_has_full_speed_keyboard(void);
bool usb_has_control(void);                 /* a gamepad or keyboard has a poll slot (set up; input not measured) */
/* Connected devices (not hubs), for the web page's receiver roles. */
typedef struct {
    uint16_t vid, pid;
    uint8_t adv;    /* role bits its interfaces advertise: 1 pad, 2 keyboard, 4 mouse */
    uint8_t active; /* role bits in use (poll slots) */
    uint8_t roles;  /* the stored roles for its model (7 automatic) */
    uint8_t port;
    char name[32];
} usb_dev_t;
int usb_devices(usb_dev_t *out, int max);
/* inside a session: */
bool usb_read_report(int slot, uint8_t *buf, int *len); /* a slot's last raw report */
bool usb_read_map(int slot, uint8_t *map64);            /* a slot's 16 x 4-byte map */
int usb_slot_device(int slot, char *what, size_t n);    /* address, or -1 if the slot is free */

/* Controllers (pads.c), inside a session. Pad set-ups are saved in NVS per
 * model (VID:PID + interface) and replace the descriptor's map; players are
 * saved per model (identical pads: plug order). */
typedef struct {
    bool used, custom, can_setup;
    uint8_t iface;   /* interface number within this device */
    uint8_t layout;  /* PADLAYOUT_AUTO, _DEFAULT or _CORE (padlayout.h): which one is in use */
    int16_t core;    /* the shell core id the pad was set up under (-1 unknown) */
    uint8_t kind; /* 1 gamepad, 2 keyboard */
    uint8_t player; /* 0 = player 1 */
    uint16_t vid, pid;
    int dev; /* same value = same device */
    char name[32];
} usb_slot_t;
bool usb_slot_get(int slot, usb_slot_t *o);
bool usb_set_player(int slot, int player);           /* this device; saved for its model */
bool usb_slot_map_write(int slot, const uint8_t *map64); /* this slot only, not saved */
/* A layout change: nothing stored; stored and on the pads; or stored but a
 * pad's map could not be written (it gets the layout at the next launch). */
typedef enum { USB_SAVE_FAILED = 0, USB_SAVE_OK, USB_SAVE_NOT_LIVE } usb_save_t;
usb_save_t usb_setup_save(int slot, const uint8_t *map64); /* save + apply to the same model */
usb_save_t usb_setup_basics(int slot); /* primary map only: directions, A and B */
usb_save_t usb_setup_forget(int slot);    /* back to the descriptor's map (this core's own layout stays its own) */
usb_save_t usb_core_layout_new(int slot); /* a layout for the running core only, from the one in use */
usb_save_t usb_core_layout_drop(int slot); /* delete it: the default (or automatic) applies again */
/* the control that moved from 'base' to 'cur' (scores; fills a 4-byte map entry) */
int usb_learn(int slot, const uint8_t *base, const uint8_t *cur, bool loose, uint8_t *entry4);
void usb_describe(int slot, const uint8_t *entry4, char *out, size_t n); /* "button 3", "D-pad up", ... */

/* Presses of pad bit 'bit' since the last read, from the 6 bytes read at core
 * register 0x024: [0..1] latch (pressed at least once), [2..5] 2-bit counts.
 * Older cores read 0 for the counts; the latch then counts as one press. */
static inline int usb_press_n(const uint8_t pr[6], int bit)
{
    int c = (pr[2 + bit / 4] >> (2 * (bit % 4))) & 3;
    int l = (pr[bit / 8] >> (bit % 8)) & 1;
    return c > l ? c : l;
}

int usb_drive_request(const uint8_t *,int,uint8_t *);
