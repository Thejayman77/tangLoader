"""Fault-inject status reads at the start of the real USB service routine."""
from pathlib import Path
import subprocess
import tempfile

main = Path(__file__).resolve().parents[1] / 'main'
usb = (main / 'usb.c').read_text()
start = usb.index('bool usb_service(')
end = usb.index('    int64_t now =', start)
code = r'''
#include "usb.h"
#include <assert.h>
#define R_STATUS 0
static usb_info_t s;
static bool s_dpad_done,s_dpad_on;
static int reads, values[2],programs;
static int shell_version(void){return 3;}
static int shell_creg_r8(int addr){
    assert(addr==R_STATUS && reads<2);
    return values[reads++];
}
static void dpad_program(void){programs++;}
static void dpad_watch(void){}
''' + usb[start:end] + r'''
    return line && dp && !dn && !detached;
}
int main(void){
    s.state=USB_ST_READY;values[0]=-1;values[1]=5;
    assert(usb_service(NULL) && reads==2 && s.state==USB_ST_READY && !programs);
    reads=0;values[1]=13;
    assert(!usb_service(NULL) && reads==2 && s.state==USB_ST_READY && !programs);
    reads=0;values[0]=5;
    assert(usb_service(NULL) && reads==1);
    reads=0;values[0]=values[1]=-1;
    assert(!usb_service(NULL) && reads==2 && s.state==USB_ST_NOBLOCK && programs==1);
    reads=0;
    assert(!usb_service(NULL) && reads==1 && programs==1);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp)/'test'
    subprocess.run(['cc','-std=gnu11','-Wall','-Werror','-I',main,'-x','c','-','-o',exe],
                   input=code.encode(),check=True)
    subprocess.run([exe],check=True)
print('PASS single miss, latched unplug, normal read, consecutive misses and absent block')
