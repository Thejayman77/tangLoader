"""Host checks for production ROM info writes and CRC handling with a synthetic card."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'main/rominfo.c').read_text()
write = source[source.index('bool rominfo_file_write('):source.index('static bool rom_path_ok(')]
crc = source[source.index('bool rominfo_crc('):source.index('/* ----', source.index('bool rominfo_crc('))]
stub = r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>
typedef unsigned int UINT;
typedef int FRESULT;
enum { FR_OK, FR_NOT_READY, FR_EXIST, FR_DENIED, FR_NO_FILE, FA_CREATE_ALWAYS=1, FA_WRITE=2, FA_READ=4 };
static unsigned s_gen,s_theme_gen,offset,calls;
static int s_f,fail;
static unsigned char rom[20123];
#define card_begin_for(user,m,n) true
#define card_end() ((void)0)
#define shell_version() 4
#define card_write_enable(x) ((void)0)
#define mount(p,v) true
#define f_mount(a,b,c) ((void)0)
#define f_mkdir(d) FR_OK
#define f_open(f,p,m) FR_OK
#define f_close(f) FR_OK
#define f_write(f,d,l,w) (*(w)=(l),fail)
#define f_unlink(p) FR_OK
#define f_rename(a,b) FR_OK
#define savefile_replace(p,d,l) FR_OK
#define card_fr_str(r) "failed"
#define heap_caps_malloc(n,f) malloc(n)
#define esp_timer_get_time() 0LL
#define esp_rom_crc32_le(c,p,n) (calls++,crc32(c,p,n))
static int f_read(int *f,uint8_t *buf,UINT n,UINT *got){
    *got=sizeof rom-offset<n?sizeof rom-offset:n;
    memcpy(buf,rom+offset,*got); offset+=*got;return FR_OK;
}
'''
checks = r'''
int main(void){
    char msg[160];
    #define put(p,b) rominfo_file_write(p,rom,16,b,msg,sizeof msg)
    assert(put("0:/ROMS/NES/INFO/A.ART",true));
    assert(put("0:/ROMS/NES/INFO/A.thm",true));
    assert(!s_gen);
    assert(put("0:/ROMS/NES/INFO/INDEX.TXT",true) && s_gen==1);
    assert(put("0:/ROMS/NES/INFO/A.ART",false) && s_gen==2);
    assert(put("0:/THEMES/TEST/A.TLB",true) && s_gen==3 && s_theme_gen==1);
    assert(!put("0:/ROMS/NES/A.ART",true));
    fail=FR_DENIED;
    assert(!put("0:/ROMS/NES/INFO/INDEX.TXT",false) && s_gen==3);
    for(int i=0;i<sizeof rom;i++)rom[i]=(unsigned char)i;
    for(int hdr=0;hdr<2;hdr++){
        if(hdr)memcpy(rom,"NES\x1A",4);
        offset=calls=0;
        uint32_t n,c,c2;
        assert(rominfo_crc("0:/A.NES",&n,&c,&c2,msg,sizeof msg));
        assert(n==sizeof rom && c==crc32(0,rom,n));
        assert(c2==crc32(0,rom+16*hdr,n-16*hdr));
        assert(calls==(hdr?6:3));
    }
    puts("PASS staged and manual writes, failed saves, menu refresh counts, multi-chunk CRC with and without NES header");
}
'''
with tempfile.TemporaryDirectory() as folder:
    exe = Path(folder) / 'check'
    subprocess.run(['cc', '-x', 'c', '-', '-lz', '-o', str(exe)],
                   input=stub+write+crc+checks, text=True, check=True)
    subprocess.run([str(exe)], check=True)
