/* Picture options per core: see picture.h. */
#include "picture.h"

#include <stdio.h>

#include "nvs.h"
#include "ops.h"
#include "shell.h"

#define R_PIC 0xB00
static uint32_t s_gen = ~0u;
static int s_core = -1, s_val = -1;

static void key(char *k, size_t n) { snprintf(k, n, "pic%02X", s_core & 0xFF); }

void picture_service(int core_id)
{
    if (shell_version() < 3) return;
    if (ops_generation() == s_gen && core_id == s_core) return;
    s_gen = ops_generation();
    s_core = core_id;
    s_val = shell_creg_r8(R_PIC);
    if (s_val < 0) return; /* no picture options in this core */
    nvs_handle_t h;
    char k[8];
    key(k, sizeof k);
    uint8_t v;
    if (nvs_open("tl", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, k, &v) == ESP_OK && (v & 15) != s_val && shell_creg_w8(R_PIC, v & 15)) s_val = v & 15;
        nvs_close(h);
    }
}

bool picture_present(void) { return s_val >= 0; }
int picture_get(void) { return s_val; }

void picture_set(int v)
{
    if (s_val < 0) return;
    s_val = v & 15;
    shell_creg_w8(R_PIC, (uint8_t)s_val);
    nvs_handle_t h;
    char k[8];
    key(k, sizeof k);
    if (nvs_open("tl", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, k, (uint8_t)s_val);
    nvs_commit(h);
    nvs_close(h);
}
