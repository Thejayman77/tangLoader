/* Pad layouts in NVS: see padlayout.h. */
#include "padlayout.h"

#include <stdio.h>
#include <string.h>

#include "nvs.h"

void padlayout_key(char k[16], uint16_t vid, uint16_t pid, int iface, int core)
{
    if (core < 0) snprintf(k, 16, "m%04X%04X%X", vid, pid, iface & 0xF);
    else snprintf(k, 16, "m%04X%04X%X%02X", vid, pid, iface & 0xF, core & 0xFF);
}

static bool get(uint16_t vid, uint16_t pid, int iface, int core, uint8_t *map64)
{
    nvs_handle_t h;
    char k[16];
    uint8_t tmp[64];
    size_t len = 64;
    padlayout_key(k, vid, pid, iface, core);
    if (nvs_open("tl", NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = nvs_get_blob(h, k, tmp, &len) == ESP_OK && len == 64; /* a short or failed read never touches map64 */
    nvs_close(h);
    if (ok && map64) memcpy(map64, tmp, 64);
    return ok;
}

int padlayout_load(uint16_t vid, uint16_t pid, int iface, int core, uint8_t map64[64])
{
    if (core >= 0 && core != PADLAYOUT_MENU_CORE && get(vid, pid, iface, core, map64)) return PADLAYOUT_CORE;
    if (get(vid, pid, iface, -1, map64)) return PADLAYOUT_DEFAULT;
    return PADLAYOUT_AUTO;
}

bool padlayout_core_has(uint16_t vid, uint16_t pid, int iface, int core)
{
    return core >= 0 && core != PADLAYOUT_MENU_CORE && get(vid, pid, iface, core, NULL);
}

bool padlayout_save(uint16_t vid, uint16_t pid, int iface, int core, const uint8_t map64[64])
{
    nvs_handle_t h;
    char k[16];
    padlayout_key(k, vid, pid, iface, core);
    if (nvs_open("tl", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_blob(h, k, map64, 64) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

bool padlayout_erase(uint16_t vid, uint16_t pid, int iface, int core)
{
    nvs_handle_t h;
    char k[16];
    padlayout_key(k, vid, pid, iface, core);
    if (nvs_open("tl", NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = nvs_erase_key(h, k);
    bool ok = (e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok && !get(vid, pid, iface, core, NULL);
}
