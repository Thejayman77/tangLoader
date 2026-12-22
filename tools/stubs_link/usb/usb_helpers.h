#pragma once
#include "usb_host.h"
#define USB_CLASS_VENDOR_SPEC 255
#define USB_TRANSFER_TYPE_BULK 2
#define USB_EP_DESC_GET_XFERTYPE(ep) ((ep)->type)
typedef struct { int bInterfaceClass, bNumEndpoints; } usb_intf_desc_t;
typedef struct { int type; } usb_ep_desc_t;
typedef struct { usb_intf_desc_t iface; usb_ep_desc_t out, in; } usb_config_desc_t;
static usb_config_desc_t config = {{255, 2}, {2}, {2}};
static inline esp_err_t usb_host_get_active_config_descriptor(usb_device_handle_t d, const usb_config_desc_t **cfg)
{ *cfg = &config; return ESP_OK; }
static inline const usb_intf_desc_t *usb_parse_interface_descriptor(const usb_config_desc_t *c, int i, int a, int *off)
{ return i || a ? NULL : &c->iface; }
static inline const usb_ep_desc_t *usb_parse_endpoint_descriptor_by_address(const usb_config_desc_t *c, int i, int a, int addr, int *off)
{ return addr == 1 ? &c->out : addr == 0x82 ? &c->in : NULL; }
