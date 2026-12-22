"""Compile the menu's busy paths with a controllable ops session."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / 'main/menu.c').read_text()


def section(start, end):
    i = src.index(start)
    return src[i:src.index(end, i)]


code = r'''
#include "ops.h"
#include <stdlib.h>
#if __has_include("startup.h")
#include "startup.h"
startup_t startup;
#endif
static bool importing;
#define card_importing() importing
typedef int app_list, dos_list;
static dos_list *games;
static bool have_dos_game;
#define set_apps(a) ((void)(a))
#define read_apps() NULL
#define read_dos() NULL
#define dos_installed() false
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
static ops_result_t result_next;
static bool reserved, s_seen_live = true;
static int s_gone_polls, hidden, opens, loads, steps;
ops_result_t ops_session_try(ops_user_t who, unsigned ms, char *m, size_t n) {
    assert((who == OPS_POLL && ms == (importing ? 10 : 200)) || (who == OPS_ART && ms == 0));
    return result_next;
}
bool ops_menu_reserve(ops_user_t who) {
    assert(!reserved);
    return reserved = result_next == OPS_OK;
}
void ops_menu_release(void) { assert(reserved); reserved = false; }
void ops_session_end(void) {}
static int poll_start(bool *contended) {
    char msg[120];
''' + section('    ops_result_t result = ops_session_try(OPS_POLL', '    t1 = esp_timer_get_time();') + r'''
    return 0;
}
#define shell_reset_state() ((void)0)
#define shell_present(p) true
#define rominfo_art_off() (++hidden)
static struct {int shown, list, last_key; bool on; char last[160],note[160];} s_art;
static struct {bool open;} s_br,s_fl;
static struct {char name[20];} s_items[1] = {{"original"}};
static int s_sel, s_top, s_n=1, s_list_gen=3;
static bool s_active=true, s_dirty;
static char s_path[]="0:/test";
enum {M_HOME,M_CARD};
static int s_mode=M_CARD;
#define render() ((void)0)
#define chooser_open() false
#define pads_is_open() false
#define scrolling() false
#define uxQueueMessagesWaiting(q) 0
#define esp_timer_get_time() 200000
#define flush_now() ((void)0)
#define rominfo_gen() 1
#define open_dir(p) (++opens,true)
#define art_target(d,dn,r,rn,k,x,w) (*(k)=4,true)
#define rominfo_art_to_core(d,r,x,y,p,w,h,m,n) (assert(reserved),++loads,strcpy(m,"sample"),true)
#define xSemaphoreGive(x) ((void)0)
#define xSemaphoreTake(x,y) ((void)0)
''' + section('static bool s_art_hide_pending;', '/* The box art the screen') + section(
    'static void art_service(void)', '/* Of the stored cores') + r'''
static void poll_hide(void) {
''' + section('        if (s_art_hide_pending) {', '        bool drawn = !s_dirty || flush()') + r'''
}
static int s_bg_shown, s_bg_retry;
static bool s_lib_force=true, s_lib_ok=true, s_lib_tried=true, s_focus_r;
static int s_rsel, s_view_start, s_nl, s_lsel, s_nv, s_view[1], builds, checks;
static uint32_t s_lib_key[4];
static char s_lib_note[200], s_msg[200];
static struct { bool force; } s_cont;
static struct { int kind; } s_left[1];
static struct {
    char dirs[1][96];
    struct { int dir; struct { char file[96]; } ri; } g[1];
    bool full;
} s_lib;
#define LIB_DIR_LEN 96
#define L_CORE 1
#define storage_gen() 1
#define sysrom_gen() 1
#define storage_sets_gen() 1
#define bg_forget() ((void)0)
#define left_make() ((void)0)
#define right_n() 0
#define card_check() (assert(reserved),++checks,1)
#define rominfo_library_build(l,m,n) (assert(reserved),strcpy(m,"ok"),++builds)
static int64_t lib_now=4000000;
#undef esp_timer_get_time
#define esp_timer_get_time() lib_now
''' + section('static void lib_service(void)', '/* Discovery (tangCade') + r'''
static bool s_bg_more;
#define BG_MORE 1
#define BG_DONE 2
#define BG_MISSING 3
#define BG_ERROR -1
#define bg_step(t,c,k,m,n) (assert(reserved),++steps,BG_MORE)
static void background_chunk(void) {
    char target[]="image", msg[20]="";
''' + section('    if (!target[0]) return;\n    if (!ops_menu_reserve(OPS_BG))', '\n}') + r'''
}
int main(void) {
    bool busy=false;
    result_next=OPS_BUS;
    assert(poll_start(&busy)==2000 && !busy && s_gone_polls==1);
#if __has_include("startup.h")
    assert(!strcmp(startup.stage,"bus"));
#endif
    result_next=OPS_BUSY;
    assert(poll_start(&busy)==20 && busy && s_gone_polls==1);
#if __has_include("startup.h")
    assert(!strcmp(startup.stage,"busy"));
#endif
    importing=true; busy=false;
    assert(poll_start(&busy)==20 && busy && s_gone_polls==1);
    importing=false;
    s_art.on=true; s_art.shown=2;
    info_service(); art_service(); background_chunk();
    assert(!opens && !loads && !steps && !s_bg_retry && s_art.on && s_art.shown==2);
    art_off(); assert(!hidden && s_art_hide_pending);
    result_next=OPS_BUS; busy=false;
    assert(poll_start(&busy)==500 && !busy && s_gone_polls==2);
    result_next=OPS_OK;
    art_service(); assert(!loads);
    poll_hide(); poll_hide(); assert(hidden==1 && !s_art_hide_pending);
    info_service(); info_service();
    art_service(); art_service(); background_chunk();
    assert(opens==1 && loads==1 && s_art.shown==4 && steps==1 && s_bg_more && !reserved);
    s_mode=M_HOME;
    result_next=OPS_BUSY;
    lib_service();
    assert(s_lib_force && s_lib_ok && !builds && !checks && !reserved);
    result_next=OPS_OK;
    lib_service();
    assert(!s_lib_force && s_lib_ok && builds==1 && !reserved);
    result_next=OPS_BUSY;
    lib_service();
    assert(!checks);
    result_next=OPS_OK;
    lib_service(); lib_service();
    assert(checks==1 && builds==1 && !reserved);
    puts("PASS busy vs bus, deferred folder, artwork hide/load, background, library rebuild and card check");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "menu-contention"
    subprocess.run(["cc", "-std=c11", "-I", str(root / "main"), "-x", "c", "-", "-o", str(exe)],
                   input=code, text=True, check=True)
    subprocess.run([str(exe)], check=True)
