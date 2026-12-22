#!/usr/bin/env python3
"""Exercise production hub recovery with a simulated USB hub.
Optional source argument permits checking that the old implementation fails.
"""
from pathlib import Path
import subprocess, tempfile, sys
src = Path(sys.argv[1] if len(sys.argv) > 1 else 'main/usb.c').read_text()
def function(name):
    import re
    m = re.search(r'^static [^\n]+\b' + name + r'\([^\n]*\)\n\{', src, re.M)
    if not m: return ''
    start=m.start(); i=m.end(); depth=1
    while depth:
        depth += (src[i]=='{') - (src[i]=='}'); i+=1
    return src[start:i]+'\n'
pre=r'''
#include <assert.h>
#include "usbclass.h"
static uint8_t usb_get_roles(uint16_t vid,uint16_t pid){return 7;}
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define MAX_DEV 8
#define MAX_PORTS 8
#define USB_ST_ENUM 1
#define USB_ST_READY 2
#define pdMS_TO_TICKS(x) (x)
typedef struct { bool used, hub, reseat; int port,addr,mps0,nports; uint16_t vid,pid; char what[40]; } udev_t;
static udev_t s_dev[MAX_DEV];
static struct { int state; } s;
static bool s_port_unsup[9], s_hub_isolation_failed;
static uint8_t s_port_tries[9],s_cur_addr,s_cur_mps0;
static int64_t s_port_retry[9],now;
static int s_hub_fails;
static int status[9], address[9], resets[9], disables[9], enumerations[9];
static int fail_port, fail_after_address, fail_disable, fail_reset, fail_read, stuck_reset, low_port;
static int collisions, calls;
static int64_t esp_timer_get_time(void) { return now+=1000; }
static void vTaskDelay(int ms) { now+=ms*1000; }
#define logf_(...) ((void)0)
static void summary(void) {}
/* the not-in-use record and poll slots, as usb.c: the production reseat() and new_addr() run on them */
#define MAX_ISS 8
typedef struct { bool used; int8_t devi; uint8_t kind, reason; } iss_t;
static iss_t s_iss[MAX_ISS];
static int s_slot_dev[4] = {-1, -1, -1, -1};
static void forget(int i) {
    if (!s_dev[i].used) return;
    for (int k = 0; k < 4; k++) if (s_slot_dev[k] == i) s_slot_dev[k] = -1;
    for (int k = 0; k < MAX_ISS; k++) if (s_iss[k].used && s_iss[k].devi == i) s_iss[k].used = false;
    s_dev[i].used = false;
}
static int new_addr(void);
static int control(uint8_t rt,uint8_t req,uint16_t val,uint16_t p,uint16_t len,uint8_t *d) {
    calls++;
    assert(s_cur_addr==1 && s_cur_mps0==64); /* cleanup must target hub, not last child */
    assert(p>0 && p<9);
    if(rt==0x23 && req==3 && val==4) {
        resets[p]++; if(fail_reset==p) return -1;
        for(int k=1;k<9;k++) if(k!=p && (status[k]&2) && address[k]==0) collisions++;
        status[p]=3 | (low_port==p ? 0x200:0) | (stuck_reset==p ? 0x10:0); address[p]=0; return 0;
    }
    if(rt==0x23 && req==1 && val==1) {
        disables[p]++; if(fail_disable==p) return -1;
        status[p]&=~(2|0x10); return 0;
    }
    if(rt==0xA3) {
        if(fail_read==p && resets[p] && !disables[p]) return -1;
        d[0]=status[p]; d[1]=status[p]>>8; d[2]=d[3]=0; return 4;
    }
    (void)len; return 0;
}
static bool enumerate(int i,int p) {
    enumerations[p]++; s_cur_addr=0; s_cur_mps0=8;
    if(fail_port==p && !fail_after_address) return false;
    int a=new_addr(); assert(a>1);
    /* a device that was not reset still answers at its address: never hand that address out */
    for(int k=1;k<9;k++) if(k!=p && (status[k]&1) && address[k]==a) collisions++;
    address[p]=a; s_cur_addr=a;
    s_dev[i]=(udev_t){.used=true,.port=p,.addr=a};
    if(fail_port==p) return false;
    return true;
}
'''
post=r'''
static void init(void) {
 memset(s_dev,0,sizeof s_dev); memset(s_iss,0,sizeof s_iss); for(int k=0;k<4;k++) s_slot_dev[k]=-1; memset(s_port_tries,0,sizeof s_port_tries);
 memset(s_port_retry,0,sizeof s_port_retry); memset(s_port_unsup,0,sizeof s_port_unsup);
 memset(resets,0,sizeof resets); memset(disables,0,sizeof disables); memset(enumerations,0,sizeof enumerations);
 memset(status,0,sizeof status); memset(address,0,sizeof address);
 s_dev[0]=(udev_t){.used=true,.addr=1,.mps0=64,.nports=3};
 for(int p=1;p<=3;p++) status[p]=1;
 fail_port=fail_after_address=fail_disable=fail_reset=fail_read=stuck_reset=low_port=0;
 collisions=calls=s_hub_fails=0; s_hub_isolation_failed=false; now=1000000;
}
int main(void) {
 init(); fail_port=1; hub_scan(1,3);
 assert(disables[1]==1 && collisions==0 && enumerations[2]==1 && enumerations[3]==1);
 assert(s_port_tries[1]==1 && s_port_retry[1]>1000000);
 int r=resets[1]; hub_scan(1,1); assert(resets[1]==r);
 now+=300000; fail_port=0; hub_scan(1,1); assert(enumerations[1]==2 && s_port_tries[1]==0);
 init(); fail_port=1; fail_after_address=1; hub_scan(1,3); assert(disables[1]==1 && port_dev(1)<0 && port_dev(2)>0);
 init(); low_port=1; hub_scan(1,3); assert(disables[1]==1 && s_port_unsup[1] && !enumerations[1] && collisions==0);
 init(); fail_port=1; fail_disable=1; hub_scan(1,3);
 assert(s_hub_isolation_failed && s_hub_fails>=16 && resets[2]==0);
 int c=calls; hub_scan(2,3); assert(calls==c);
 init(); fail_reset=1; hub_scan(1,3); assert(!enumerations[1] && disables[1]==1 && enumerations[2]==1);
 init(); fail_read=1; hub_scan(1,3); assert(!enumerations[1] && disables[1]==1 && enumerations[2]==1);
 init(); stuck_reset=1; hub_scan(1,3); assert(!enumerations[1] && disables[1]==1 && enumerations[2]==1);
 init(); for(int i=1;i<MAX_DEV;i++) s_dev[i]=(udev_t){.used=true,.port=8};
 hub_scan(1,3); assert(!resets[1]);
 init(); hub_scan(1,3); assert(port_dev(1)>0 && port_dev(2)>0 && port_dev(3)>0 && !collisions);
 hub_scan(1,3); assert(resets[1]==1 && resets[2]==1 && resets[3]==1);
 /* Reseat: port 1's device (address 2) waits for a slot; port 3's (address 4) is unplugged, freeing
  * one. Port 1 is only marked: before its port is reset, a device attaching on port 4 must not be
  * given address 2, which port 1's device still answers at. Then port 1 is reset and set up again. */
 init(); s_dev[0].nports=4;
 hub_scan(1,3); assert(address[1]==2 && address[2]==3 && address[3]==4 && !collisions);
 s_slot_dev[0]=port_dev(1); s_slot_dev[1]=port_dev(2); s_slot_dev[2]=port_dev(3); s_slot_dev[3]=port_dev(2);
 s_iss[0]=(iss_t){true,(int8_t)port_dev(1),1,1};
 int e1=enumerations[1]; status[3]=0; hub_scan(3,3);
 assert(port_dev(3)<0);
 status[4]=1; hub_scan(4,4);
 assert(!collisions); /* the old reseat forgot port 1 at once: port 4 got address 2 */
 assert(port_dev(4)>0 && address[4]==4 && port_dev(1)>0 && s_dev[port_dev(1)].reseat && enumerations[1]==e1);
 int r1=resets[1]; hub_scan(1,1);
 assert(resets[1]==r1+1 && enumerations[1]==e1+1 && port_dev(1)>0 && !s_dev[port_dev(1)].reseat && address[1]==2 && !collisions);
 hub_scan(1,1); assert(enumerations[1]==e1+1); /* once */
 puts("PASS: hub isolation, address retargeting, retries, reset failures/timeouts, unsupported devices, capacity, normal enumeration and reseat on removal");
}
'''
code=pre+'\n'.join(function(n) for n in ['free_slot','new_addr','reseat','backoff_us','port_backoff_us','port_dev','hub_disable_port','hub_scan'])+post
with tempfile.TemporaryDirectory(prefix='tl-usb-hub-') as td:
    p=Path(td); (p/'test.c').write_text(code)
    subprocess.run(['cc','-std=c11','-g','-fsanitize=address,undefined','-Wall','-Wextra','-Wno-unused-parameter','-Imain','main/usbclass.c',str(p/'test.c'),'-o',str(p/'test')],check=True)
    subprocess.run([str(p/'test')],check=True)
