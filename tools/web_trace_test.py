#!/usr/bin/env python3
"""Exercise the production HTTP tracing block, including socket error semantics."""
from pathlib import Path
import subprocess, tempfile
root = Path(__file__).resolve().parents[1]
s = (root / 'main/web.c').read_text()
block = s[s.index('#define WEB_TRACE_N'):s.index('/* WEB_TRACE_END */')]
prefix = r'''
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <assert.h>
#include <errno.h>
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define ESP_OK 0
#define HTTPD_SOCK_ERR_INVALID -1
#define HTTPD_SOCK_ERR_TIMEOUT -3
#define HTTPD_SOCK_ERR_FAIL -2
typedef void *httpd_handle_t;
typedef struct { int rssi; } wifi_ap_record_t;
static int64_t now, send_delay;
static int send_result, send_error;
static uint32_t largest=8000;
static int64_t esp_timer_get_time(void) { return now; }
static uint32_t heap_caps_get_free_size(int caps) { (void)caps; return 12000; }
static uint32_t heap_caps_get_largest_free_block(int caps) { (void)caps; return largest; }
static int esp_wifi_sta_get_ap_info(wifi_ap_record_t *ap) { ap->rssi=-70; return 0; }
static int fake_send(int fd, const char *buf, size_t len, int flags) {
 (void)fd;(void)buf;(void)len;(void)flags;now+=send_delay;errno=send_error;return send_result;
}
#define send fake_send
'''
test = r'''
int main(void) {
 s_trace=calloc(1,sizeof *s_trace);assert(s_trace);
 trace_begin("/api/cores?private=value");now+=100;
 send_result=3;send_delay=500;send_error=0;largest=4096;
 assert(trace_send(NULL,1,"abcdef",6,0)==3);
 now+=200;trace_finish(0);
 web_trace_t t=s_trace->ring[0];
 assert(t.total_us==800 && t.send_us==500 && t.max_send_us==500);
 assert(t.bytes==3 && t.calls==1 && t.largest_start==8000 && t.largest_min==4096);
 assert(!strcmp(t.path,"/api/cores") && t.free_start==12000);
 int errors[]={EAGAIN,EINTR,EINVAL,EBADF,EFAULT,ENOTSOCK,ENOMEM,ECONNRESET};
 int expected[]={-3,-3,-1,-1,-1,-1,-2,-2};
 for(unsigned i=0;i<sizeof errors/sizeof errors[0];i++) {
  trace_begin("/test");send_result=-1;send_error=errors[i];send_delay=20;
  assert(trace_send(NULL,1,"a",1,0)==expected[i]);assert(errno==errors[i]);
  trace_finish(-1);assert(s_trace->current.send_errno==errors[i]);
  assert(s_trace->current.bytes==0 && s_trace->current.calls==1);
 }
 uint32_t before=s_trace->count;send_result=1;send_delay=0;
 assert(trace_send(NULL,1,"a",1,0)==1 && s_trace->count==before);
 assert(trace_send(NULL,1,NULL,0,0)==HTTPD_SOCK_ERR_INVALID);
 for(int i=0;i<WEB_TRACE_N+2;i++) {trace_begin("/fast");now+=10;trace_finish(0);}
 assert(s_trace->longest.seq==1 && s_trace->longest.total_us==800);
 assert(s_trace->ring[(s_trace->count-1)%WEB_TRACE_N].seq==s_trace->count);
 free(s_trace);s_trace=NULL;trace_begin("/no-memory");trace_finish(0);
 assert(trace_send(NULL,1,"a",1,0)==1);
 puts("PASS production HTTP trace: timing, partial sends, unchanged errno mapping, memory minima, ring wrap, retained longest, allocation failure");
}
'''
with tempfile.TemporaryDirectory() as tmp:
 p=Path(tmp);(p/'test.c').write_text(prefix+block+test)
 subprocess.run(['clang','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-o',str(p/'test'),str(p/'test.c')],check=True)
 subprocess.run([str(p/'test')],check=True)
