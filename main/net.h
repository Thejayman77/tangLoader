#pragma once
#include <stdbool.h>
#include <stddef.h>

/* WiFi station using credentials saved in NVS ("wifi <ssid> <password>" on the
 * console), configurable hostname applied at boot. */
void net_init(void);
const char *net_hostname(void);
const char *net_saved_hostname(void);
bool net_save_hostname(const char *name);
bool net_set_credentials(const char *ssid, const char *pass); /* saves and reconnects */
void net_describe(char *buf, size_t n);                       /* one-line status */
