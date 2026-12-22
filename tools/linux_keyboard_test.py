"""Check the loader's Linux keyboard gate without replacing a running FPGA."""
from pathlib import Path
import subprocess
import tempfile

main = Path(__file__).resolve().parents[1] / 'main'
usb = (main / 'usb.c').read_text()
menu = (main / 'menu.c').read_text()
predicate = usb[usb.index('bool usb_has_full_speed_keyboard('):usb.index('bool usb_has_control(')]
gate = menu[menu.index('    bool bare = !p[0]'):menu.index('    snprintf(s_msg, sizeof s_msg, " starting %s ...", name);')]
code = r'''
#include "usb.h"
#include "usbclass.h"
#include "linux_slot.h"
#include "linux_setup.h"
#include <assert.h>
#include <strings.h>
static usb_info_t s;
static int s_slot_dev[4]={-1,-1,-1,-1};
static unsigned s_slot_kind[4];
static struct {bool used,reseat;} s_dev[8];
static char s_msg[120];
bool storage_header(int id, core_header_t *h){
    *h=(core_header_t){.magic=CORE_MAGIC,.data_len=907418,.data_crc32=0x86ce652d,.usercode=0xc6b0};
    return true;
}
''' + predicate + r'''
static bool allowed(const char *p, bool approved){
    int id=1;
    const char *name=p;
    core_header_t ch;
''' + gate + r'''
    (void)name;
    return true;
}
int main(void){
    s.state=USB_ST_READY;s.speed=USB_SPEED_FULL;
    s_slot_dev[0]=0;s_dev[0].used=true;s_slot_kind[0]=USB_KIND_HID;
    assert(!allowed("",false));
    assert(!allowed(TL_NORMAL,false) && !allowed(TL_INSTALL,true));
    assert(allowed("0:/ROMS/NES/test.nes",false));
    s_slot_kind[0]=USB_KIND_MOUSE;
    assert(!allowed(TL_NORMAL,false));
    s_slot_dev[3]=4;s_slot_kind[3]=USB_KIND_KEYBOARD;s_dev[4].used=true;
    assert(allowed(TL_NORMAL,false) && allowed(TL_INSTALL,true));
    s_dev[4].reseat=true;
    assert(!allowed(TL_NORMAL,false));
    s_dev[4].reseat=false;s.speed=USB_SPEED_LOW;
    assert(!allowed(TL_NORMAL,false));
    s.speed=USB_SPEED_FULL;s.state=USB_ST_ENUM;
    assert(!allowed(TL_NORMAL,false));
    s.state=USB_ST_READY;s_slot_dev[3]=-1;
    assert(!allowed(TL_INSTALL,true));
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp)/'test'
    subprocess.run(['cc','-std=gnu11','-Wall','-Werror','-I',main,'-x','c','-','-o',exe],
                   input=code.encode(),check=True)
    subprocess.run([exe],check=True)
print('PASS Linux keyboard gate, gamepad, mouse, composite, speed, reconnect and removal')
