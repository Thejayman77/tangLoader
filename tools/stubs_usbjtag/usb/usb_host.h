/* host test stub (tools/usbjtag_test.c): the parts of ESP-IDF's USB host API
 * the usbjtag transport uses; the test implements the functions. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
static inline const char *esp_err_to_name(esp_err_t e) { return e == ESP_OK ? "ESP_OK" : "ESP_FAIL"; }
typedef void *usb_device_handle_t;
typedef enum { USB_TRANSFER_STATUS_COMPLETED, USB_TRANSFER_STATUS_ERROR, USB_TRANSFER_STATUS_CANCELED } usb_transfer_status_t;
typedef struct usb_transfer_s usb_transfer_t;
typedef void (*usb_transfer_cb_t)(usb_transfer_t *t);
struct usb_transfer_s {
    uint8_t *data_buffer;
    int num_bytes, actual_num_bytes, timeout_ms;
    usb_transfer_status_t status;
    usb_device_handle_t device_handle;
    uint8_t bEndpointAddress;
    usb_transfer_cb_t callback;
    void *context;
};
esp_err_t usb_host_transfer_alloc(size_t size, int n_iso, usb_transfer_t **t);
esp_err_t usb_host_transfer_free(usb_transfer_t *t);
esp_err_t usb_host_transfer_submit(usb_transfer_t *t);
esp_err_t usb_host_endpoint_halt(usb_device_handle_t d, uint8_t ep);
esp_err_t usb_host_endpoint_flush(usb_device_handle_t d, uint8_t ep);
esp_err_t usb_host_endpoint_clear(usb_device_handle_t d, uint8_t ep);
esp_err_t usb_host_lib_set_root_port_power(bool on);
void esp_restart(void);
