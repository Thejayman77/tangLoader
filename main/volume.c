/* Master volume: the S3 keeps the level and gives it to every core that has
 * the tangLoader audio block (register 0x800). Hotkeys in the core change the
 * level directly; this reads it back and saves it. */
#include "volume.h"

#include "esp_timer.h"
#include "nvs.h"
#include "ops.h"
#include "shell.h"

#define R_LEVEL 0x800
static int s_level = 18;
static uint32_t s_gen = ~0u;
static bool s_push;
static int64_t s_read_t;

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open("tl", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "volume", (uint8_t)s_level);
    nvs_commit(h);
    nvs_close(h);
}

void volume_init(void)
{
    nvs_handle_t h;
    if (nvs_open("tl", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v;
        if (nvs_get_u8(h, "volume", &v) == ESP_OK && v <= 31) s_level = v;
        nvs_close(h);
    }
}

int volume_get(void) { return s_level; }

void volume_set(int level)
{
    s_level = level < 0 ? 0 : level > 31 ? 31 : level;
    save();
    s_push = true;
}

void volume_service(void)
{
    if (shell_version() < 3) return;
    if (ops_generation() != s_gen || s_push) { /* new core, or set from the web */
        if (shell_creg_w8(R_LEVEL, (uint8_t)s_level)) {
            s_gen = ops_generation();
            s_push = false;
        }
        return;
    }
    int64_t now = esp_timer_get_time();
    if (now - s_read_t < 1000000) return;
    s_read_t = now;
    int v = shell_creg_r8(R_LEVEL);
    if (v >= 1 && v <= 31 && v != s_level) { /* changed by the hotkeys */
        s_level = v;
        save();
    }
}
