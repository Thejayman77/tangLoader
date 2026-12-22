/* host test stub (tools/link_test.c) */
#pragma once
#include <stdint.h>
typedef int nvs_handle_t;
typedef int esp_err_t;
typedef enum { NVS_READONLY, NVS_READWRITE } nvs_open_mode_t;
static inline esp_err_t nvs_open(const char *n, nvs_open_mode_t m, nvs_handle_t *h) { (void)n; (void)m; *h = 1; return 0; }
extern int test_nvs_u8; /* -1: key missing */
static inline esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v) { (void)h; (void)k; if (test_nvs_u8 < 0) return -1; *v = (uint8_t)test_nvs_u8; return 0; }
static inline esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) { (void)h; (void)k; (void)v; return 0; }
static inline esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return 0; }
static inline void nvs_close(nvs_handle_t h) { (void)h; }
