/* Master volume: the S3 keeps the level and gives it to every core that has
 * the tangLoader audio block (register 0x800). Hotkeys in the core change the
 * level directly; this reads it back and saves it. */
#include "volume.h"

#include <stdatomic.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "nvs.h"
#include "ops.h"
#include "shell.h"

#define R_LEVEL 0x800
#define R_ROUTE 0x802
#define R_SPEAKER_DVI 0x803
static atomic_bool s_seamless = true;
static atomic_int s_applied_dvi = -1;
static atomic_uint s_display_gen = ~0u;
static atomic_int s_route = 1;
static SemaphoreHandle_t s_route_mutex;
static atomic_uint s_route_gen = ~0u;
static atomic_int s_applied_route;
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
    s_route_mutex = xSemaphoreCreateMutex();
    nvs_handle_t h;
    if (nvs_open("tl", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v;
        if (nvs_get_u8(h, "volume", &v) == ESP_OK && v <= 31) s_level = v;
        if (nvs_get_u8(h, "audio_route", &v) == ESP_OK && v >= 1 && v <= 3) s_route = v;
        if (nvs_get_u8(h, "seamless", &v) == ESP_OK && v <= 1) s_seamless = v;
        nvs_close(h);
    }
}

int volume_get(void) { return s_level; }

void volume_label(char *text, size_t size)
{
    int level = volume_get();
    int percent = (level * 100 + 15) / 31;
    snprintf(text, size, "Volume  < %3d%% >", percent);
}

void volume_set(int level)
{
    s_level = level < 0 ? 0 : level > 31 ? 31 : level;
    save();
    s_push = true;
}

int audio_route_get(void) { return s_route; }
const char *audio_route_name(int route)
{
    return route == 1 ? "Speaker" : route == 2 ? "HDMI" : "Both";
}
bool audio_route_set(int route)
{
    if (route < 1 || route > 3 || !s_route_mutex) return false;
    xSemaphoreTake(s_route_mutex, portMAX_DELAY);
    bool ok = route == s_route;
    nvs_handle_t h;
    if (!ok && nvs_open("tl", NVS_READWRITE, &h) == ESP_OK) {
        ok = nvs_set_u8(h, "audio_route", route) == ESP_OK && nvs_commit(h) == ESP_OK;
        if (ok) s_route = route;
        nvs_close(h);
    }
    xSemaphoreGive(s_route_mutex);
    return ok;
}
bool audio_seamless_get(void) { return s_seamless; }

bool audio_seamless_set(bool enabled)
{
    if (!s_route_mutex) return false;
    xSemaphoreTake(s_route_mutex, portMAX_DELAY);
    bool ok = enabled == s_seamless;
    nvs_handle_t h;
    if (!ok && nvs_open("tl", NVS_READWRITE, &h) == ESP_OK) {
        ok = nvs_set_u8(h, "seamless", enabled) == ESP_OK && nvs_commit(h) == ESP_OK;
        if (ok) s_seamless = enabled;
        nvs_close(h);
    }
    xSemaphoreGive(s_route_mutex);
    return ok;
}

bool audio_seamless_supported(void) { return s_display_gen == ops_generation(); }
int audio_seamless_applied(void)
{
    int dvi = s_applied_dvi;
    return audio_seamless_supported() && dvi >= 0 ? !dvi : -1;
}
bool audio_route_supported(void)
{
    return s_route_gen == ops_generation();
}
int audio_route_applied(void) { return audio_route_supported() ? s_applied_route : 0; }
static void route_service(void)
{
    static uint32_t checked_gen = ~0u;
    uint32_t gen = ops_generation();
    int route = s_route;
    if (checked_gen != gen) {
        int reg = shell_creg_r8(R_ROUTE);
        if (reg < 0) return;
        if (reg < 0xa9 || reg > 0xab) {
            checked_gen = gen;
            return;
        }
        int display = shell_creg_r8(R_SPEAKER_DVI);
        if (display < 0) return;
        checked_gen = gen;
        if (display == 0xd0 || display == 0xd1) {
            s_applied_dvi = display & 1;
            s_display_gen = gen;
        }
        s_applied_route = reg & 3;
        s_route_gen = gen;
    }
    int dvi = !s_seamless;
    if (s_display_gen == gen && s_applied_dvi != dvi) {
        s_applied_dvi = -1;
        if (shell_creg_w8(R_SPEAKER_DVI, dvi) && shell_creg_r8(R_SPEAKER_DVI) == (0xd0 | dvi))
            s_applied_dvi = dvi;
    }
    if (s_route_gen == gen && s_applied_route != route) {
        s_applied_route = 0;
        if (shell_creg_w8(R_ROUTE, route) && shell_creg_r8(R_ROUTE) == (0xa8 | route))
            s_applied_route = route;
    }
}

void volume_service(void)
{
    if (shell_version() < 3) return;
    route_service();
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
