"""Replay ready-controller, busy and hotkey paths from production menu.c."""
from pathlib import Path
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[1]/'main/menu.c').read_text()
a = src.index('static struct ui_sample {')
b = src.index('/* s_mx held;',a)
c = src.index('        static int64_t next_service;')
d = src.index('        if (act == OSD_WORK)',c)
# Only the existing controller dependencies are stubbed. Test both clocks
# and the real decision to issue controller, save and OSD service calls.
discovery = src[src.index('static bool s_disc_failed['):src.index('/* A new core') ]
stub = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
typedef long long ticks_t;
#define int64_t ticks_t
#define portMUX_TYPE int
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) ((void)0)
#define portEXIT_CRITICAL(m) ((void)0)
#define CORE_ID_MAX 99
static uint32_t generation;
static uint32_t storage_gen(void){return generation;}
static int64_t now;
static int64_t esp_timer_get_time(void) {return now;}
static bool opened, new_game=true;
static int service_calls, save_calls;
#define SH_RESP_MENU 1
#define SH_FLAGS_CLR 2
#define USB_ST_READY 3
static struct {int state;} usb;
#define usb_info() (&usb)
#define osd_take_open() false
#define osd_is_open() opened
#define shell_version() 3
#define usb_service(p) (++service_calls)
#define volume_service() ((void)0)
#define picture_service(i) ((void)0)
#define turbo_service(i) ((void)0)
#define save_poll() (++save_calls,false)
#define shell_cmd(a,b,c) true
#define osd_sd_active() false
#define lease_checking() false
#define reload_requested(id) false
#define ops_session_end() ((void)0)
#define osd_forget() ((void)0)
#define allow_reload(t) false
#define ops_generation() 0
#define tl_bridge_poll(x) false
#define tl_bridge_stop() ((void)0)
#define tl_launch_finished() false
#define lease_active() false
#define lease_dirty() false
#define lease_next_check() false
#define osd_sd_tick(x) (x)
#define TL_NORMAL "normal"
static int live_flags;
static unsigned reload_count, dos_generation;
static bool dos_direct, fast55;
#define card_launch_core_id() 0
#define core_title(a,b,c) ((void)0)
#define osd_present() true
#define osd_open(a,b) (opened=true,now+=7000,true)
#define osd_service(h) OSD_NONE
typedef enum { OSD_NONE, OSD_EXIT, OSD_RESET, OSD_SAVE_EXIT } osd_action_t;
static char s_last_rom[2];
'''
driver = r'''
static int sample(bool shell,bool have_st,uint32_t st){
    int64_t t2=now;
    bool save_due=false;
    int next=50;
'''
test = r'''
    return next;
}
int main(void){
    assert(!menu_arcade_failed(4) && !menu_discovery_gen());
    discovery_result(4,true);
    assert(menu_arcade_failed(4) && menu_discovery_gen()==1);
    discovery_result(4,true);
    assert(menu_discovery_gen()==1);
    generation++;
    assert(!menu_arcade_failed(4));
    discovery_result(4,true);
    assert(menu_arcade_failed(4) && menu_discovery_gen()==2);
    discovery_retry();
    assert(!menu_arcade_failed(4) && menu_discovery_gen()==3);
    discovery_result(4,true);
    discovery_result(4,false);
    assert(!menu_arcade_failed(4) && menu_discovery_gen()==5);
    usb.state=USB_ST_READY;
    for(int i=0;i<20;i++){
        now=100000+i*50000;
        assert(sample(true,true,0)==50);
    }
    assert(service_calls==4 && save_calls==4 && s_ui[1].peak==50000);
    now+=50000;
    assert(sample(true,true,SH_RESP_MENU)==50 && opened);
    assert(service_calls==5 && s_osd_open_us==7000);
    now+=50000;
    assert(sample(true,true,0)==50 && service_calls==6);
    ui_sample(false,true);
    assert(s_osd_open_us==7000);
    opened=false;new_game=true;now+=3000000;
    assert(sample(true,true,0)==50 && s_ui[1].peak==0 && service_calls==7);
    assert(sample(false,false,0)==1000);
    assert(sample(true,false,0)==100);
    now+=50000;ui_sample(false,true);now+=110000;ui_sample(false,false);
    char json[384];menu_ui_times(json,sizeof json);
    assert(strstr(json,"\"home_peak_us\":110000") && strstr(json,"\"osd_open_us\":-1"));
    assert(strstr(json,"\"home_window_us\":110000"));
    menu_window_reset();
    now+=900000;ui_sample(false,false);
    assert(s_window_peak[0]==0 && s_ui[0].peak==900000);
    now+=70000;ui_sample(false,false);
    assert(s_window_peak[0]==70000 && s_ui[0].peak==900000);
    puts("PASS discovery revision, menu poll cadence, save frequency, hotkey, reset and UI diagnostics");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    name=Path(tmp)/'menu'
    subprocess.run(['cc','-x','c','-','-o',str(name)],input=stub+discovery+src[a:b]+driver+src[c:d]+test,text=True,check=True)
    subprocess.run([str(name)],check=True)
