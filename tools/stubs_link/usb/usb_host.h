/* host test stub (tools/link_test.c): the USB host API parts link.c uses */
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
static inline const char *esp_err_to_name(esp_err_t e) { return e == ESP_OK ? "ESP_OK" : "ESP_FAIL"; }
#define ESP_INTR_FLAG_LEVEL1 0
typedef void *usb_device_handle_t;
typedef void *usb_host_client_handle_t;
typedef enum { USB_SPEED_LOW, USB_SPEED_FULL, USB_SPEED_HIGH } usb_speed_t;
typedef struct { uint16_t idVendor, idProduct; } usb_device_desc_t;
typedef struct { usb_speed_t speed; } usb_device_info_t;
typedef enum { USB_HOST_CLIENT_EVENT_NEW_DEV, USB_HOST_CLIENT_EVENT_DEV_GONE } usb_host_client_event_t;
typedef struct {
    usb_host_client_event_t event;
    union { struct { uint8_t address; } new_dev; struct { usb_device_handle_t dev_hdl; } dev_gone; };
} usb_host_client_event_msg_t;
typedef void (*usb_host_client_event_cb_t)(const usb_host_client_event_msg_t *, void *);
typedef struct {
    bool is_synchronous; int max_num_event_msg;
    struct { usb_host_client_event_cb_t client_event_callback; void *callback_arg; } async;
} usb_host_client_config_t;
typedef struct { int intr_flags; } usb_host_config_t;
#define USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS 1
esp_err_t usb_host_install(const usb_host_config_t *c);
esp_err_t usb_host_lib_handle_events(int t, uint32_t *flags);
esp_err_t usb_host_device_free_all(void);
esp_err_t usb_host_client_register(const usb_host_client_config_t *c, usb_host_client_handle_t *h);
esp_err_t usb_host_client_handle_events(usb_host_client_handle_t h, int t);
esp_err_t usb_host_device_open(usb_host_client_handle_t c, uint8_t addr, usb_device_handle_t *d);
esp_err_t usb_host_device_close(usb_host_client_handle_t c, usb_device_handle_t d);
esp_err_t usb_host_get_device_descriptor(usb_device_handle_t d, const usb_device_desc_t **dd);
esp_err_t usb_host_device_info(usb_device_handle_t d, usb_device_info_t *i);
esp_err_t usb_host_interface_claim(usb_host_client_handle_t c, usb_device_handle_t d, uint8_t i, uint8_t a);
esp_err_t usb_host_interface_release(usb_host_client_handle_t c, usb_device_handle_t d, uint8_t i);
