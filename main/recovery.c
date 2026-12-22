// All callers own the ops lock. Re-observe hardware before changing the record.
#include "lease.h"
#include <string.h>
#include <stdio.h>
#ifndef RECOVERY_TEST
#include "esp_system.h"
#include "esp_random.h"
#include "sd.h"
#include "shell.h"
#include "ops.h"
#include "storage.h"
#include "gowin.h"
#include "jtag.h"
#endif
#define MENU_UC 0xe601u
static bool menu_crc(uint32_t *out)
{
    int slot;
    ops_flash_record(&slot,out);
    return slot==0 && *out && storage_verify_menu(*out,MENU_UC);
}
bool session_menu(int id)
{
    uint32_t crc;
    return id==0 && menu_crc(&crc) && crc==lease_menu_crc();
}
static bool bytes(unsigned a,uint8_t dst[16])
{
    for(int i=0;i<16;i++){
        int r=shell_creg_r8(a+i);
        if(r<0)return false;
        dst[i]=r;
    }
    return true;
}
static bool stage_token(const uint8_t cid[16],const check_image *proof)
{
    uint8_t token[16],readback[16];
    uint32_t crc;
    if(shell_creg_r8(0xb19)!=0x37 || shell_creg_r8(0xb18)!=1 || !menu_crc(&crc))
        return false;
    esp_fill_random(token,sizeof token);
    for(int i=0;i<16;i++)if(!shell_creg_w8(0xb40+i,token[i]))return false;
    if(shell_creg_r8(0xb18)!=3 || !bytes(0xb40,readback) || memcmp(token,readback,16))return false;
    if(!proof)return lease_arm(cid,token,crc);
    int gen=shell_creg_r8(0xb15);
    if(gen<0 || shell_creg_r8(0xb67)!=0x40 || shell_creg_r8(0xb1b)!=1)return false;
    uint32_t body=0,len=0;
    for(int i=3;i>=0;i--){
        int b=shell_creg_r8(0xb1c+i),l=shell_creg_r8(0xb04+i);
        if(b<0 || l<0)return false;
        body=body*256u+b;len=len*256u+l;
    }
    return shell_creg_r8(0xb1b)==1 && proof->body==body && proof->length==len &&
        shell_creg_r8(0xb15)==gen && (check_expected(proof)?lease_start_check(cid,token,crc,proof,gen):
        pin_INSTALL(proof)?lease_install(cid,token,crc,proof):lease_arm(cid,token,crc));
}
bool session_stage(const uint8_t cid[16]){return stage_token(cid,NULL);}
bool session_check_stage(const uint8_t cid[16],const check_image *proof)
{
    return (check_expected(proof)||pin_INSTALL(proof)||pin_TLRW(proof)) && stage_token(cid,proof);
}
static bool fresh_card(void)
{
    sd_info_t info;
    uint8_t cid[16],again[16];
    bool ok=sd_init(&info) && sd_extent_identity(cid) && sd_extent_identity(again) &&
        !memcmp(cid,again,16) && lease_match(cid,NULL);
    return shell_cmd(SH_SPI_CFG,255<<8|1,NULL) && ok;
}
static bool menu_live(void)
{
    uint32_t st;
    jtag_reset();
    uint32_t uc=gw_usercode();
    jtag_reset();
    shell_reset_state();
    return uc==MENU_UC && shell_present(NULL) && shell_cmd(SH_STATUS,0,&st) && st>>24==1;
}
static bool lost(void)
{
    printf("Linux storage unclean, reset reason %d\n",(int)esp_reset_reason());
    return lease_lost();
}
static bool identity(void)
{
    uint8_t pair[32];
    return shell_creg_block_read(0xb40,pair,sizeof pair) && lease_match(pair+16,pair);
}
static bool host(int bits,int status)
{
    return (bits&1) && shell_creg_r8(0xb18)==bits &&
        shell_creg_r8(0xb14)==0 && shell_creg_r8(0xb12)==status;
}
static bool finish_release(void)
{
    if(!lease_checking())return lease_clean();
    // The guest cannot write while held. The save request advanced generation once.
    int gen=shell_creg_r8(0xb66),code=shell_creg_r8(0xb64);
    if(gen<0 || code<0 || shell_creg_r8(0xb67)!=0x40 ||
       shell_creg_r8(0xb65)!=7 || shell_creg_r8(0xb15)!=((gen+1)&255) ||
       !host(7,1) || !identity())return false;
    return lease_finish_check(gen,code);
}
bool session_confirm_release(void)
{
    return host(7,1) && identity() && fresh_card() && host(7,1) && identity() && finish_release();
}
bool session_recover(unsigned core,int *flags,bool handoff)
{
    if(!lease_attachable())return false;
    if(handoff && core!=10)return false;
    if(core==1)
        return session_menu(0) && menu_live() && (lease_installer() || fresh_card()) &&
            menu_live() && lost();
    if(core!=10 || shell_creg_r8(0xb10)!=0x53 || shell_creg_r8(0xb13)!=2 ||
       shell_creg_r8(0xb19)!=0x37)return false;
    int bits=shell_creg_r8(0xb18);
    int f=shell_creg_r8(0xb14);
    if(bits<0 || f<0)return false;
    *flags=f;
    if(f&1){
        if(bits!=2 || !identity() || shell_creg_r8(0xb18)!=2 ||
           ((f=shell_creg_r8(0xb14))<0 || !(f&1)))return false;
        *flags=f;
        return !lease_forcing() || lease_resume();
    }
    // A restart after seal but before release can leave the host
    // holding an armed descriptor. It cannot provide a clean receipt.
    int status=shell_creg_r8(0xb12);
    if(status!=1 && !(bits==3 && (status==9 || status==5)))return false;
    if(!host(bits,status))return false;
    if(handoff)return bits==7 && identity(); // normal job verifies ownership itself
    if(!session_menu(0) || !fresh_card() || !host(bits,status))return false;
    uint8_t token[16],cid[16];
    if(!bytes(0xb40,token) || !bytes(0xb50,cid) || !host(bits,status))return false;
    if(bits==7 && lease_match(cid,token) && !lease_forcing()) {
        printf("Linux release receipt verified, reset reason %d\n",(int)esp_reset_reason());
        return finish_release();
    }
    // A held but never released grant cannot prove clean shutdown.
    return lost();
}

// A missing shell by itself proves nothing. Require stable JTAG identity,
// READY, and DONE low, including once more inside the replacement lock.
bool session_blank(void)
{
    if(!lease_attachable())return false;
    jtag_reset();
    if(gw_idcode()!=GW2AR18_IDCODE)return false;
    uint32_t a=gw_status(),b=gw_status();
    jtag_reset();
    return a==b && (a&GW_STATUS_READY) && !(a&(GW_STATUS_DONE_FINAL|GW_STATUS_EDIT_MODE)) &&
        gw_idcode()==GW2AR18_IDCODE;
}
#include "no_shell.inc"
