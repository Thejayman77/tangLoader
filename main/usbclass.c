/* USB interface classification and poll-slot configuration: usbclass.h. */
#include "usbclass.h"

int usb_iface_kind(uint8_t cls, uint8_t sub, uint8_t proto, bool mice)
{
    if (cls == 3) {
        if (sub == 1 && proto == 1) return USB_KIND_KEYBOARD;
        if (sub == 1 && proto == 2) return mice ? USB_KIND_MOUSE : USB_KIND_SKIP;
        return USB_KIND_HID;
    }
    if (cls == 0xFF && sub == 0x5D && proto == 0x01) return USB_KIND_XINPUT;
    return USB_KIND_SKIP;
}

uint8_t usb_slot_cfg(int player, int kind)
{
    return (uint8_t)(1 | ((player & 1) << 1) | (kind == USB_KIND_KEYBOARD ? 4 : 0) | (kind == USB_KIND_MOUSE ? 8 : 0));
}

uint8_t usb_role_bit(int kind)
{
    return kind == USB_KIND_KEYBOARD ? 2 : kind == USB_KIND_MOUSE ? 4 :
           (kind == USB_KIND_HID || kind == USB_KIND_XINPUT) ? 1 : 0;
}

bool usb_role_allowed(uint8_t roles, int kind) { return (roles & usb_role_bit(kind)) != 0; }

int usb_slot_pick(const uint8_t used_kind[4], int kind)
{
    for (int i = 0; i < 4; i++)
        if (!used_kind[i]) return i;
    if (kind == USB_KIND_MOUSE || !usb_role_bit(kind)) return -1; /* a mouse never takes a slot from anything */
    for (int i = 3; i >= 0; i--)
        if (used_kind[i] == USB_KIND_MOUSE) return i;
    return -1;
}
