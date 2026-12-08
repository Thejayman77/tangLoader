/* USB interface classification and poll-slot configuration (docs/USB.md, docs/MOUSE.md). Pure, host-tested
 * by tools/usbclass_test.c. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { USB_KIND_SKIP = 0, USB_KIND_HID = 1, USB_KIND_KEYBOARD = 2, USB_KIND_XINPUT = 3, USB_KIND_MOUSE = 4 };

/* An interface's kind from its class, subclass and protocol: a boot keyboard (3/1/1), a boot mouse (3/1/2,
 * only when the fabric has mice: feature bit 5; else skipped as before), another HID interface (judged by its
 * report descriptor), XInput (FF/5D/01), anything else skipped. */
int usb_iface_kind(uint8_t cls, uint8_t sub, uint8_t proto, bool mice);

/* A poll slot's configuration byte (slot +0x00): [0] enabled, [1] player 2, [2] keyboard, [3] mouse. */
uint8_t usb_slot_cfg(int player, int kind);

/* Receiver roles: bit 0 gamepad, bit 1 keyboard, bit 2 mouse; 7 = automatic/all.
 * Apply before allocating a poll slot. XInput uses the gamepad role. */
bool usb_role_allowed(uint8_t roles, int kind);
uint8_t usb_role_bit(int kind); /* the role bit of an interface kind (0: none) */

/* The poll slot for a new interface of 'kind', given each slot's current kind (0 free; slots hold
 * USB_KIND_HID for every gamepad). A free slot if there is one. Otherwise a gamepad (HID, XInput) or a
 * keyboard takes the last mouse's slot: the loader is controlled by pads and keyboards, never by a mouse,
 * so a mouse gives way and never takes a slot from anything. -1: no slot. */
int usb_slot_pick(const uint8_t used_kind[4], int kind);
