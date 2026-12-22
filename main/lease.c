// Serialized by ops except for the web admission counter. Boot precedes services.
#include "lease.h"
#include "portable.h"
#include <stdatomic.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#ifndef LEASE_DIR
#define LEASE_DIR "/cores"
#endif
#define PATH LEASE_DIR "/linux.v1"
#define TMP PATH ".tmp"
enum { CLEAR, LIVE, FORCING, DIRTY, INVALID };
typedef struct { uint32_t magic, state; uint8_t cid[16],token[16]; uint32_t menu_crc;
    check_image image;
    uint8_t attempt,rerun,generation,code;
    uint32_t crc; } Record;
static Record saved;
static atomic_uint state=INVALID;
static atomic_uint web;
static _Thread_local unsigned own_web;
static atomic_bool finishing;
static _Thread_local bool owner;
static _Thread_local bool force_authorized;
void lease_end_turn(void)
{
    if(owner) {owner=false;finishing=false;}
    force_authorized=false;
}
bool lease_take_force(void)
{
    bool allowed=force_authorized && lease_forcing();
    force_authorized=false;
    return allowed;
}
static uint32_t checksum(const Record *r)
{
    uint32_t c=~0u;
    const unsigned char *p=(const unsigned char *)r;
    for(unsigned i=0;i<sizeof *r-4;i++){
        c^=p[i];
        for(int j=0;j<8;j++)c=(c>>1)^((c&1)?0xedb88320u:0);
    }
    return ~c;
}
static bool readback(int fd,Record *r)
{
    char extra;
    bool ok=read(fd,r,sizeof *r)==sizeof *r && read(fd,&extra,1)==0;
    return !close(fd) && ok && r->magic==0x544c5303 && r->state>=LIVE &&
        r->state<=DIRTY && checksum(r)==r->crc;
}
static bool verify(const char *path,const Record *r)
{
    Record check;
    int fd=open(path,O_RDONLY);
    return fd>=0 && readback(fd,&check) && !memcmp(r,&check,sizeof check);
}
void lease_boot(bool mounted)
{
    owner=false;force_authorized=false;finishing=false;
    state=INVALID;
    if(!mounted)return;
    int fd=open(PATH,O_RDONLY);
    if(fd<0){if(errno==ENOENT)state=CLEAR;return;}
    if(readback(fd,&saved)) state=saved.state;
}
bool lease_active(void){unsigned s=state;return (s!=CLEAR && s!=DIRTY) || (finishing && !owner);}
bool lease_attachable(void){return state==LIVE || state==FORCING;}
bool lease_dirty(void){return state!=CLEAR;}
bool lease_forcing(void){return state==FORCING;}
bool lease_web_begin(void)
{
    web++;
    if(!finishing && !lease_active()){own_web++;return true;}
    web--;
    return false;
}
void lease_web_end(void){if(own_web){own_web--;web--;}}
static bool persist(unsigned target)
{
    Record r=saved;
    state=INVALID;
    r.magic=0x544c5303;r.state=target;r.crc=checksum(&r);
    if(unlink(TMP) && errno!=ENOENT)return false;
    int fd=open(TMP,O_WRONLY|O_CREAT|O_EXCL,0600);
    if(fd<0)return false;
    bool ok=write(fd,&r,sizeof r)==sizeof r && fsync(fd)==0;
    if(close(fd) || !ok || !verify(TMP,&r) || rename(TMP,PATH) || !verify(PATH,&r))
        return false;
    saved=r;state=target;
    return true;
}
// Recognize the interrupted RAM-heavy installer only for recovery.
// New launches must always pass the current pin_INSTALL.
static bool prior_installer(const check_image *p){
    /* V2 installer: tangLoaderLinux controller/release/v2/installer.sh
     * (reproducible; sha256 cda73ea5390c50ba2c3beb16133c7df2b602ede240f76adc384fdc43334e9152). */
    static const uint8_t hash[32]={205,167,62,165,57,12,80,186,44,59,235,22,19,60,125,242,182,2,237,226,64,247,106,220,56,79,220,67,51,78,145,82};
    return p && portable_extent(p->base,p->count) && p->length==6742812 &&
        p->body==418071734u && !memcmp(p->digest,hash,32);
}
bool lease_installer(void)
{
    return (state==DIRTY || lease_attachable()) && !saved.attempt &&
        (pin_INSTALL(&saved.image) || prior_installer(&saved.image)) && verify(PATH,&saved);
}
static bool arm(const uint8_t cid[16],const uint8_t token[16],uint32_t menu_crc,const check_image *installer)
{
    uint8_t any=0, all=255;
    for(int i=0;i<16;i++){any|=token[i];all&=token[i];}
    unsigned previous=state;
    if(previous!=CLEAR && !(installer && previous==DIRTY && lease_installer()))return false;
    if(!menu_crc || !any || all==255)return false;
    state=INVALID;
    if(web){state=previous;return false;}
    memset(&saved,0,sizeof saved);
    saved.code=255;
    if(installer)saved.image=*installer;
    saved.menu_crc=menu_crc;
    memcpy(saved.token,token,16);
    memcpy(saved.cid,cid,16);
    return persist(LIVE);
}
bool lease_arm(const uint8_t cid[16],const uint8_t token[16],uint32_t crc)
{
    return arm(cid,token,crc,NULL);
}
bool lease_install(const uint8_t cid[16],const uint8_t token[16],uint32_t crc,const check_image *proof)
{
    return pin_INSTALL(proof) && arm(cid,token,crc,proof);
}
static bool remove_record(void)
{
    if(state!=LIVE || !verify(PATH,&saved) || unlink(PATH))return false;
    // Keep competing requests out until this same menu poll has made
    // the intended replacement or re-opened the launch file.
    owner=true;finishing=true;state=CLEAR;
    return true;
}
bool lease_force(void)
{
    if(!lease_attachable() || !verify(PATH,&saved))return false;
    force_authorized=persist(FORCING);
    return force_authorized;
}

bool lease_match(const uint8_t cid[16],const uint8_t *token)
{
    return lease_attachable() && !memcmp(cid,saved.cid,16) &&
        (!token || !memcmp(token,saved.token,16));
}
uint32_t lease_menu_crc(void){return lease_attachable()?saved.menu_crc:0;}
bool lease_resume(void)
{
    force_authorized=false;
    return lease_attachable() && verify(PATH,&saved) &&
        (state==LIVE || persist(LIVE));
}
bool lease_lost(void)
{
    if(!lease_attachable() || !verify(PATH,&saved))return false;
    owner=true;finishing=true;
    return persist(DIRTY);
}
bool lease_clean(void){return saved.attempt==0 && remove_record();}
bool lease_checking(void){return lease_attachable() && saved.attempt!=0;}
int lease_last_code(void){return state==DIRTY && saved.attempt ? saved.code : -1;}
int lease_next_check(void)
{
    if(state!=DIRTY)return 0;
    if(!saved.attempt)return 1;
    return saved.attempt==1 && saved.rerun && saved.code==2 ? 2 : 0;
}
bool check_expected(const check_image *image)
{
    static const uint8_t pinned[32]={
0x2c,0xfa,0x2d,0xee,0xc8,0xa2,0x89,0xeb,0x59,0x64,0xe4,0xe2,0x80,0x3f,0x54,0xba,0x91,0x2d,0x92,0xfd,0x41,0xca,0xc2,0x26,0x95,0x24,0x0e,0x52,0x2d,0x39,0x5b,0xb5
    };
    return image && portable_extent(image->base,image->count) &&
        image->length==3966140 && image->body==0x07b5c5fa &&
        !memcmp(image->digest,pinned,sizeof pinned);
}
bool lease_start_check(const uint8_t cid[16],const uint8_t token[16],uint32_t crc,
                       const check_image *image,uint8_t generation)
{
    int attempt=lease_next_check();
    if(!attempt || !check_expected(image) || !verify(PATH,&saved) ||
       memcmp(saved.cid,cid,16) || !crc || !memcmp(saved.token,token,16))return false;
    uint8_t any=0,all=255;
    for(int i=0;i<16;i++){any|=token[i];all&=token[i];}
    if(!any || all==255)return false;
    state=INVALID;
    if(web){state=DIRTY;return false;}
    saved.menu_crc=crc;
    saved.image=*image;
    saved.attempt=attempt;
    saved.rerun=0;
    saved.generation=generation;
    memcpy(saved.token,token,16);
    // LIVE plus attempt is STARTED. Any interruption consumes this attempt.
    return persist(LIVE);
}
bool lease_finish_check(int gen,int code)
{
    if(state!=LIVE || !lease_checking() || !verify(PATH,&saved) ||
       !check_expected(&saved.image) || gen!=saved.generation || code<0 || code>255)
        return false;
    if(code==0 || code==1)return remove_record();
    saved.code=code;
    saved.rerun=code==2 && saved.attempt==1;
    owner=true;finishing=true;
    return persist(DIRTY);
}

// An explicit user request starts a new series, never a clean grant.
// Called with ops serialization. Bind confirmation to the failed attempt.
bool lease_manual(uint8_t tag[16],bool confirm,int *code)
{
    if(state!=DIRTY || lease_next_check() || !saved.attempt || !verify(PATH,&saved))return false;
    *code=saved.code;
    if(!confirm){memcpy(tag,saved.token,16);return true;}
    if(memcmp(tag,saved.token,16))return false;
    saved.attempt=0;saved.rerun=0;saved.code=255;
    return persist(DIRTY);
}

bool pin_TLRW(const check_image *p){
 static const unsigned char hash[32]={115,57,134,179,42,216,135,16,81,69,144,147,75,205,42,87,129,120,131,131,225,41,255,171,74,133,248,132,160,189,200,116};
 return p && portable_extent(p->base,p->count) && p->length==4104220 &&
   p->body==3216669712u && !memcmp(p->digest,hash,32);
}

bool pin_INSTALL(const check_image *p){
    /* V2 installer: tangLoaderLinux controller/release/v2/installer.sh
     * (reproducible; sha256 67bb5f46d30be00866cef809d9c9b040d93a452de2607ff725d1d39e0ec6f477). */
    static const uint8_t hash[32]={103,187,95,70,211,11,224,8,102,206,248,9,217,201,176,64,217,58,69,45,226,96,127,247,37,209,211,158,14,198,244,119};
    return p && portable_extent(p->base,p->count) && p->length==6401560 &&
        p->body==1588603422u && !memcmp(p->digest,hash,32);
}
