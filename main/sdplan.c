#include "portable.h"
#include "sdplan.h"
#include <string.h>

static uint32_t get16(const uint8_t *p) { return p[0] | p[1]<<8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p+2)<<16; }
static void put32(uint8_t *p,uint32_t v) { for(int i=0;i<4;i++) p[i]=v>>(8*i); }
static bool blank(const uint8_t *p) { return !memcmp(p,(uint8_t[16]){0},16); }

static bool dos_boot(const sd_snapshot *s,sd_layout a)
{
    if(!a.valid || (a.type[0]!=11 && a.type[0]!=12) || blank(s->cid))return false;
    const uint8_t *b=s->boot;
    uint32_t spc=b[13], total=get32(b+32), span=get32(b+36);
    uint64_t meta=get16(b+14)+(uint64_t)b[16]*span;
    if (get16(b+510)!=0xaa55 || get16(b+11)!=512 || !spc || spc>128 ||
        (spc&(spc-1)) || !get16(b+14) || !b[16] || b[16]>2 ||
        get16(b+17) || get16(b+19) || get16(b+22) || get32(b+28)!=a.start[0] ||
        !span || total> a.length[0] || meta>=total) return false;
    uint32_t clusters=(total-meta)/spc;
    if (clusters<65525 || (uint64_t)span*128<clusters+2 ||
        get32(b+44)<2 || get32(b+44)>=clusters+2) return false;
    return true;
}

bool sd_dos(const sd_snapshot *s)
{
    return dos_boot(s,sd_plan(s));
}

sd_layout sd_plan(const sd_snapshot *s)
{
    sd_layout a={.message="No supported MBR"};
    if (!s->sectors || get16(s->mbr+510)!=0xaa55) return a;
    uint32_t end=1;
    int active=0;
    for(int i=0;i<4;i++) {
        const uint8_t *p=s->mbr+446+16*i;
        if (blank(p)) continue;
        uint32_t first=get32(p+8), len=get32(p+12);
        a.start[i]=first; a.length[i]=len; a.type[i]=p[4];
        if (!p[4] || p[4]==0xee || p[4]==5 || p[4]==0x0f || p[4]==0x85 ||
            (p[0]!=0 && p[0]!=0x80) || !first || !len ||
            first>=s->sectors || len>s->sectors-first) return a;
        if (p[0] && ++active>1) return a;
        for(int j=0;j<i;j++)
            if(a.length[j] && first<a.start[j]+a.length[j] && first+len>a.start[j]) return a;
        if (end<first+len) end=first+len;
    }
    a.valid=true;
    a.free_sectors=s->sectors-end;
    a.message="Inspection only for this layout";
    for(int i=0;i<4;i++){
        if(!a.type[i])continue;
        if(a.start[i]<2 || (i!=2 && a.type[i]!=11 && a.type[i]!=12))return a;
    }
    if(!a.type[0])return a;
    uint64_t floor=(uint64_t)a.start[0]+a.length[0];
    if(a.type[2]){
        a.installed=a.type[2]==0x83 && !s->mbr[SD_SLOT] && a.start[2]>=floor &&
                    portable_extent(a.start[2],a.length[2]);
        a.message=a.installed?"Linux partition present":"Slot 3 is occupied";
        return a;
    }
    if(!dos_boot(s,a))return a;
    for(int i=0;i<4;i++){
        if(!a.length[i])continue;
        uint64_t end=(uint64_t)a.start[i]+a.length[i];
        uint64_t begin=(end+8191)/8192*8192;
        if(begin<floor || begin>=s->sectors)continue;
        uint64_t limit=s->sectors;
        for(int j=0;j<4;j++){
            uint64_t left=a.start[j],right=left+a.length[j];
            if(right>begin && left<limit)limit=left;
        }
        if(begin+SD_LINUX_LENGTH<=limit && (!a.proposed || begin<a.proposed))
            a.proposed=(uint32_t)begin;
    }
    a.eligible=a.proposed!=0;
    a.message=a.eligible?"Add 16 GiB Linux in slot 3":"No aligned 16 GiB gap after partition 1";
    return a;
}

bool sd_propose(const sd_snapshot *s,uint8_t result[512])
{
    if (!sd_plan(s).eligible) return false;
    memcpy(result,s->mbr,512);
    uint8_t *p=result+SD_SLOT;
    // Inactive Linux primary. Both CHS addresses exceed the legacy range.
    p[1]=p[5]=0xfe;
    p[2]=p[3]=p[6]=p[7]=0xff;
    p[4]=0x83;
    put32(p+8,sd_plan(s).proposed);
    put32(p+12,SD_LINUX_LENGTH);
    return true;
}

sd_outcome sd_create(const sd_snapshot *preview,const sd_backend *backend)
{
    // One caller under the platform ops lock. Avoid using the menu task stack.
    static uint8_t proposed[512];
    static sd_snapshot check;
    if (!sd_propose(preview,proposed) || !backend->snapshot(&check) ||
        memcmp(&check,preview,sizeof check) || !backend->backup(&check) ||
        !backend->snapshot(&check) || memcmp(&check,preview,sizeof check)) return SD_NO_CHANGE;
    if (!backend->commit(proposed) || !backend->snapshot(&check) ||
        check.sectors!=preview->sectors || memcmp(check.cid,preview->cid,16) ||
        memcmp(check.mbr,proposed,512) || memcmp(check.boot,preview->boot,512) ||
        !sd_plan(&check).installed) return SD_UNKNOWN;
    return SD_VERIFIED;
}
