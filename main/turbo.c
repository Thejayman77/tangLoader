/* Turbo rate per core: see turbo.h. */
#include "turbo.h"

#include <stdio.h>

#include "nvs.h"
#include "ops.h"
#include "shell.h"

#define R_TURBO 0xB01
static uint32_t s_gen = ~0u;
static int s_core = -1, s_val = -1;

static void key(char *k, size_t n) { snprintf(k, n, "turbo%02X", s_core & 0xFF); }

void turbo_service(int core_id)
{
    if (shell_version() < 3) return;
    if (ops_generation() == s_gen && core_id == s_core) return;
    s_gen = ops_generation();
    s_core = core_id;
    s_val = shell_creg_r8(R_TURBO);
    if (s_val < 0) return; /* no turbo setting in this core */
    s_val &= 3;
    nvs_handle_t h;
    char k[12];
    key(k, sizeof k);
    uint8_t v;
    if (nvs_open("tl", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, k, &v) == ESP_OK && (v & 3) != s_val && shell_creg_w8(R_TURBO, v & 3)) s_val = v & 3;
        nvs_close(h);
    }
}

bool turbo_present(void) { return s_val >= 0; }
int turbo_get(void) { return s_val; }
const char *turbo_name(int v)
{
    static const char *n[4] = {" Off ", "10/s ", "15/s ", "30/s "};
    return n[v & 3];
}

void turbo_set(int v)
{
    if (s_val < 0) return;
    s_val = v & 3;
    shell_creg_w8(R_TURBO, (uint8_t)s_val);
    nvs_handle_t h;
    char k[12];
    key(k, sizeof k);
    if (nvs_open("tl", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, k, (uint8_t)s_val);
    nvs_commit(h);
    nvs_close(h);
}
