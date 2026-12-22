"""Exercise the actual reinstall checks against a temporary identity store and mock SD."""
from pathlib import Path
import subprocess
import tempfile

main = Path(__file__).resolve().parents[1] / 'main'
sd = (main/'sd.c').read_text()
card = (main/'cardfs.c').read_text()
code = r'''
#include <assert.h>
#define LINUX_ID_PATH "linux.id"
#include "extent.h"
#include "binding.h"
#include "sd.h"
static bool dirty, journal, moved, swapped, fail_write;
static sd_info_t s_info={.sectors=61069312};
static struct extent card={16777216,SD_LINUX_LENGTH,{1,2,3}};
static unsigned writes;
static uint8_t disk[4096],buffer[512];
static bool lease_dirty(void){return dirty;}
static bool lease_active(void){return dirty;}
static bool lease_installer(void){return false;}
static bool journal_pending(void){return journal;}
static bool native_confirm(const struct extent *e){return !moved && !memcmp(e,&card,sizeof card);}
bool sd_extent_identity(uint8_t c[16]){memcpy(c,card.cid,16);c[0]+=swapped;return true;}
bool sd_native_read(uint32_t n,uint8_t *data){
    assert(n>=card.base && n<card.base+8);
    memcpy(data,disk+512*(n-card.base),512);return true;
}
static int shell_version(void){return 4;}
static bool shell_buf_write(int off,const uint8_t *b,int n){memcpy(buffer+off,b,n);return true;}
static bool shell_buf_read(int off,uint8_t *b,int n){memcpy(b,buffer+off,n);return true;}
static void sc_clear(void){}
static int sd_cmd(int cmd,uint32_t n,int token){
    uint8_t c[16];
    assert(cmd==24 && n==card.base+2 && token==255);
    assert(setup_pending(c) && !memcmp(c,card.cid,16));return 0;
}
#define SH_SD_WRBLK 1
static bool shell_cmd(int cmd,int arg,uint32_t *r){
    assert(cmd==SH_SD_WRBLK && !arg);*r=0;
    if(fail_write)return false;
    writes++;memcpy(disk+1024,buffer,512);return true;
}
static bool wait_not_busy(int t){return t==1000;}
''' + sd[sd.index('bool sd_clear_linux_superblock('):] + r'''
typedef struct {uint8_t key[32]; bool reinstall;} linux_approval;
''' + card[card.index('static bool blank_header('):card.index('int card_setup_preview(')] + r'''
static void volume(void){
    uint8_t *sb=disk+1024;
    memset(disk,0,sizeof disk);
    sb[56]=0x53;sb[57]=0xef;sb[6]=64;sb[24]=2;
    memcpy(sb+104,setup_uuid,16);memcpy(sb+120,"TLROOT",6);
    uint32_t crc=~0u;
    for(int i=0;i<1020;i++){
        crc^=sb[i];
        for(int k=0;k<8;k++)crc=(crc>>1)^((crc&1)?0x82f63b78u:0);
    }
    memcpy(sb+1020,&crc,4);
}
int main(void){
    linux_approval r={.reinstall=true};
    location_key(r.key,&card);
    assert(setup_action(&card,false)==1 && !commit_setup(&card,&r));
    linux_approval fresh=r;fresh.reinstall=false;
    assert(commit_setup(&card,&fresh));
    assert(!commit_setup(&card,&r));
    volume();
    assert(setup_action(&card,false)==2 && setup_match(card.cid,disk+1024,true));
    assert(setup_action(&card,true)==1 && !commit_setup(&card,&fresh));
    struct extent other=card;
    other.base+=8192;
    assert(!setup_action(&other,true));
    other=card;other.cid[2]++;
    assert(!setup_action(&other,true));
    r.key[29]++;assert(!commit_setup(&card,&r));r.key[29]--;
    dirty=true;assert(!commit_setup(&card,&r));dirty=false;
    journal=true;assert(!commit_setup(&card,&r));journal=false;
    moved=true;assert(!commit_setup(&card,&r));moved=false;
    disk[1024+104]^=1;assert(!commit_setup(&card,&r));volume();
    disk[1024+1021]^=1;assert(!commit_setup(&card,&r));volume();
    swapped=true;assert(!commit_setup(&card,&r));swapped=false;
    assert(setup_action(&card,false)==2 && setup_match(card.cid,disk+1024,true));
    fail_write=true;assert(!commit_setup(&card,&r));fail_write=false;
    assert(setup_action(&card,false)==2 && setup_match(card.cid,disk+1024,true));
    assert(!writes && commit_setup(&card,&r) && writes==1);
    assert(!setup_volume(disk+1024) && setup_action(&card,false)==1);
    assert(!commit_setup(&card,&r));
    volume();assert(setup_match(card.cid,disk+1024,true));
    memset(disk,0,sizeof disk);
    assert(commit_setup(&card,&r) && writes==1);
    assert(setup_action(&card,false)==1);
    puts("PASS fresh, resume, original card, blank, changed card/partition, bad volume, interrupted reinstall");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    subprocess.run(['cc','-std=gnu11','-Wall','-Werror','-I',main,'-x','c','-','-o','test'],
                   cwd=tmp,input=code,text=True,check=True)
    subprocess.run(['./test'],cwd=tmp,check=True)
