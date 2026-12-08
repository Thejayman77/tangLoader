#pragma once
#include <stdbool.h>
#include <stddef.h>

/* WiFi station using credentials saved in NVS ("wifi <ssid> <password>" on the
 * console), hostname/mDNS "tangloader" (http://tangloader.local). */
void net_init(void);
bool net_set_credentials(const char *ssid, const char *pass); /* saves and reconnects */
void net_describe(char *buf, size_t n);                       /* one-line status */
