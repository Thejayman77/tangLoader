/* Host test of main/usbclass.c (docs/MOUSE.md):
 *   cc -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -I main tools/usbclass_test.c main/usbclass.c \
 *      -o /tmp/usbclass_test && /tmp/usbclass_test
 * Cases: a boot keyboard; a boot mouse with and without the fabric's mice (feature bit 5); a HID gamepad
 * (subclass 0); a HID with boot subclass and protocol 0 (judged by its descriptor); XInput; a mass-storage
 * and a hub interface skipped; the configuration byte of each kind on each player. */
#include <stdio.h>
#include "usbclass.h"

static int fails, checks;
static void chk(const char *what, int got, int want)
{
    checks++;
    if (got != want) { printf("FAIL %s: got %d want %d\n", what, got, want); fails++; }
}

int main(void)
{
    chk("boot keyboard", usb_iface_kind(3, 1, 1, true), USB_KIND_KEYBOARD);
    chk("boot keyboard, no mice in the fabric", usb_iface_kind(3, 1, 1, false), USB_KIND_KEYBOARD);
    chk("boot mouse", usb_iface_kind(3, 1, 2, true), USB_KIND_MOUSE);
    chk("boot mouse, older fabric: skipped as before", usb_iface_kind(3, 1, 2, false), USB_KIND_SKIP);
    chk("HID gamepad", usb_iface_kind(3, 0, 0, true), USB_KIND_HID);
    chk("HID, boot subclass, protocol 0", usb_iface_kind(3, 1, 0, true), USB_KIND_HID);
    chk("XInput", usb_iface_kind(0xFF, 0x5D, 0x01, true), USB_KIND_XINPUT);
    chk("vendor, not XInput", usb_iface_kind(0xFF, 0x5D, 0x02, true), USB_KIND_SKIP);
    chk("mass storage", usb_iface_kind(8, 6, 0x50, true), USB_KIND_SKIP);
    chk("hub", usb_iface_kind(9, 0, 0, true), USB_KIND_SKIP);
    chk("cfg: gamepad, player 1", usb_slot_cfg(0, USB_KIND_HID), 0x01);
    chk("cfg: gamepad, player 2", usb_slot_cfg(1, USB_KIND_HID), 0x03);
    chk("cfg: keyboard, player 1", usb_slot_cfg(0, USB_KIND_KEYBOARD), 0x05);
    chk("cfg: mouse, player 1", usb_slot_cfg(0, USB_KIND_MOUSE), 0x09);
    chk("cfg: mouse, player 2", usb_slot_cfg(1, USB_KIND_MOUSE), 0x0B);
    chk("cfg: XInput, player 2", usb_slot_cfg(1, USB_KIND_XINPUT), 0x03);
    /* The two tested composite receivers plus the gamepad: five advertised inputs,
     * but only three selected roles. Test both enumeration orders. */
    int kinds[] = {USB_KIND_KEYBOARD, USB_KIND_MOUSE, USB_KIND_KEYBOARD, USB_KIND_MOUSE, USB_KIND_HID};
    int masks[] = {4, 4, 2, 2, 7};
    for (int reverse = 0; reverse < 2; reverse++) {
        int slots = 0, pads = 0, keyboards = 0, mice = 0;
        for (int j = 0; j < 5; j++) {
            int i = reverse ? 4 - j : j;
            if (!usb_role_allowed(masks[i], kinds[i])) continue;
            slots++;
            pads += kinds[i] == USB_KIND_HID;
            keyboards += kinds[i] == USB_KIND_KEYBOARD;
            mice += kinds[i] == USB_KIND_MOUSE;
        }
        chk("receiver roles: three slots", slots, 3);
        chk("receiver roles: pad retained", pads, 1);
        chk("receiver roles: one keyboard", keyboards, 1);
        chk("receiver roles: one mouse", mice, 1);
    }
    for (int kind = 1; kind <= 4; kind++) {
        chk("all roles preserves interfaces", usb_role_allowed(7, kind), 1);
        chk("no roles excludes interfaces", usb_role_allowed(0, kind), 0);
    }
    chk("XInput is a pad", usb_role_allowed(1, USB_KIND_XINPUT), 1);
    /* Slot choice: mice give way to pads and keyboards (F1, 2026-12-08 fresh install). */
    {
        const uint8_t K = USB_KIND_KEYBOARD, M = USB_KIND_MOUSE, P = USB_KIND_HID;
        uint8_t freeslots[4] = {0, 0, 0, 0}, one[4] = {K, M, 0, 0};
        chk("pick: first free", usb_slot_pick(freeslots, M), 0);
        chk("pick: next free", usb_slot_pick(one, P), 2);
        /* two keyboard+mouse receivers in either enumeration order, then the pad */
        uint8_t a[4] = {K, M, K, M}, b[4] = {M, K, M, K};
        chk("pick: pad takes the last mouse (K M K M)", usb_slot_pick(a, P), 3);
        chk("pick: pad takes the last mouse (M K M K)", usb_slot_pick(b, P), 2);
        chk("pick: XInput takes a mouse", usb_slot_pick(a, USB_KIND_XINPUT), 3);
        chk("pick: keyboard takes a mouse", usb_slot_pick(a, K), 3);
        chk("pick: a mouse never takes a slot", usb_slot_pick(a, M), -1);
        uint8_t pads[4] = {P, P, K, K};
        chk("pick: no mouse to give way: none", usb_slot_pick(pads, P), -1);
        chk("pick: keyboard does not displace a pad", usb_slot_pick(pads, K), -1);
        chk("pick: skipped kind never placed", usb_slot_pick(a, USB_KIND_SKIP), -1);
        /* the receiver case end to end: after the pad, a second pad takes the other mouse */
        a[usb_slot_pick(a, P)] = P;
        chk("pick: second pad takes the other mouse", usb_slot_pick(a, P), 1);
        a[1] = P;
        chk("pick: then no mouse is left", usb_slot_pick(a, P), -1);
    }
    chk("XInput is not a keyboard", usb_role_allowed(2, USB_KIND_XINPUT), 0);
    if (fails) { printf("FAILED: %d\n", fails); return 1; }
    printf("PASS: %d checks (classification, configuration, receiver roles, composite allocation)\n", checks);
    return 0;
}
