"""Inject startup failures into production menu_init and the OTA decision."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1] / 'main'
menu = (root / 'menu.c').read_text()
main = (root / 'main.c').read_text()
create = menu[menu.index('void menu_init(void)'):menu.index('void menu_key(int k)')]
trial = main[main.index('    esp_ota_img_states_t ota_st;'):main.index('    printf("ram: internal free')]
stub = r'''
#include "startup.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
startup_t startup;
static void *s_scr,*s_sent,*s_items,*s_ri,*s_keys,*s_mx,*s_shots,*s_shot_done,*s_req_done,*s_req_one;
static int fail, allocations, renders, confirmations, waits;
static void *allocate(void) { return ++allocations == fail ? NULL : &startup; }
#define heap_caps_calloc(...) allocate()
#define xQueueCreate(...) allocate()
#define xSemaphoreCreateMutex() allocate()
#define xSemaphoreCreateBinary() allocate()
#define nvs_handle_t int
#define nvs_open(...) 1
#define nvs_get_u8(...) 1
#define nvs_close(h) ((void)0)
#define ESP_OK 0
static int saver_minutes[2], s_saver_delay, s_fine;
#define left_make() ((void)0)
#define render() (++renders)
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define heap_caps_get_free_size(c) (16384u)
#define heap_caps_get_largest_free_block(c) (fail == 11 ? 5000u : 12000u)
#define pdPASS 1
#define xTaskCreate(f,n,bytes,...) (assert(bytes == 8192), startup.largest_before_menu >= bytes)
typedef int esp_ota_img_states_t;
typedef struct { const char *label; } esp_partition_t;
static esp_partition_t partition = {"trial"};
#define esp_ota_get_running_partition() (&partition)
#define esp_ota_get_state_partition(p,s) (*(s)=1,ESP_OK)
#define ESP_OTA_IMG_PENDING_VERIFY 1
#define vTaskDelay(t) (++waits)
#define esp_ota_mark_app_valid_cancel_rollback() (++confirmations,ESP_OK)
'''
test = r'''
}
int main(void) {
    startup.storage_ready = startup.link_ready = startup.web_ready = true;
    for (fail = 1; fail <= 10; fail++) {
        allocations = 0;
        menu_init();
        assert(!startup.menu_created && !renders && !strcmp(startup.stage,"menu_alloc_failed"));
    }
    allocations = 0;
    menu_init();
    assert(renders == 1 && !startup.menu_created && !strcmp(startup.stage,"task_create_failed"));
    confirm();
    assert(!confirmations && waits == 150);
    fail = allocations = 0;
    menu_init();
    assert(startup.menu_created && renders == 2);
    startup.polls++;
    confirm();
    assert(!confirmations);
    startup.completed++;
    startup.link_ready = false;
    confirm();
    assert(!confirmations);
    startup.link_ready = true;
    confirm();
    assert(confirmations == 1);
    puts("PASS menu allocation failures, fragmented heap, stalled poll, missing link and healthy OTA");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'test'
    subprocess.run(['cc','-std=c11','-I',root,'-x','c','-','-o',exe],
                   input=stub+create+'static void confirm(void) {\n'+trial+test, text=True, check=True)
    subprocess.run([exe], check=True)
