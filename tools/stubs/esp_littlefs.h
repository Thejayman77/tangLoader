/* host test stub (tools/storage_test.c): the test's folder stands in for LittleFS */
#pragma once
#include <stddef.h>
#include "nvs.h" /* esp_err_t, ESP_OK */
typedef struct {
    const char *base_path, *partition_label;
    int format_if_mount_failed;
} esp_vfs_littlefs_conf_t;
esp_err_t esp_littlefs_format(const char *);
#ifdef STORAGE_TEST
esp_err_t esp_vfs_littlefs_register(const esp_vfs_littlefs_conf_t *);
#else
static inline esp_err_t esp_vfs_littlefs_register(const esp_vfs_littlefs_conf_t *c) { (void)c; return ESP_OK; }
#endif
static inline esp_err_t esp_littlefs_info(const char *l, size_t *t, size_t *u) { (void)l, *t = *u = 0; return ESP_OK; }
static inline const char *esp_err_to_name(esp_err_t e) { (void)e; return "?"; }
