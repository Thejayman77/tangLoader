#include "table_recovery.h"
#include <string.h>

bool sd_signature(const uint8_t *p)
{
    return !memcmp(p,"EFI PART",8) || !memcmp(p,"LUKS\xba\xbe",6) ||
        !memcmp(p,"SKUL\xba\xbe",6) || !memcmp(p+3,"NTFS    ",8) ||
        !memcmp(p+3,"EXFAT   ",8) || !memcmp(p+54,"FAT1",4) ||
        !memcmp(p+82,"FAT32",5) || (p[510]==85 && p[511]==170) ||
        (p[56]==0x53 && p[57]==0xef && p[24]<=6 &&
         !p[25] && !p[26] && !p[27]) || !memcmp(p,"XFSB",4);
}

static region_result gpt(const sd_snapshot *s,sector_fetch fetch)
{
    if(!sd_plan(s).eligible) return REGION_IO;
    uint8_t buf[512];
    for(int i=0;i<2;i++){
        if(!fetch(i?s->sectors-1:1,buf)) return REGION_IO;
        if(!memcmp(buf,"EFI PART",8)) return REGION_GPT;
    }
    return REGION_BLANK;
}
bool sd_gpt_clear(const sd_snapshot *s,sector_fetch fetch)
{
    return gpt(s,fetch)==REGION_BLANK;
}
region_result sd_edges(const sd_snapshot *s,sector_fetch fetch,unsigned width)
{
    if(width!=64 && width!=2048)return REGION_IO;
    region_result result=gpt(s,fetch);
    if(result!=REGION_BLANK) return result;
    uint8_t buf[512];
    for(int side=0;side<2;side++){
        uint32_t first=sd_plan(s).proposed+(side?SD_LINUX_LENGTH-width:0);
        for(unsigned i=0;i<width;i++){
            if(!fetch(first+i,buf)) return REGION_IO;
            if(sd_signature(buf)) return REGION_SIGNATURE;
            for(int j=0;j<512;j++) if(buf[j]) {result=REGION_DATA;break;}
        }
    }
    return result;
}

static bool same_card(const sd_snapshot *a,const sd_snapshot *b)
{
    return a->sectors==b->sectors && !memcmp(a->cid,b->cid,16) &&
        !memcmp(a->boot,b->boot,512);
}
sd_outcome sd_restore(const sd_snapshot *original,const sd_backend *backend)
{
    static uint8_t proposed[512];
    static sd_snapshot current,check;
    if(!sd_propose(original,proposed) || !backend->backup(original) ||
       !backend->snapshot(&current) || !same_card(original,&current)) return SD_NO_CHANGE;
    if(!memcmp(current.mbr,original->mbr,512)) return SD_VERIFIED;
    /* Restore is explicitly confirmed by the caller. Preserve all foreign
     * tables with plausible entries, including extended and protective MBRs
     * that the narrow Linux planner deliberately cannot interpret. */
    if(memcmp(current.mbr,proposed,512) &&
       (memcmp(current.mbr,original->mbr,SD_SLOT) ||
        memcmp(current.mbr+SD_SLOT+16,original->mbr+SD_SLOT+16,512-SD_SLOT-16))){
        const uint8_t *m=current.mbr;
        if(m[510]==85 && m[511]==170){
            bool plausible=true;
            for(int i=0;i<4;i++){
                const uint8_t *p=m+446+16*i;
                if(!memcmp(p,(uint8_t[16]){0},16))continue;
                if(!p[4] || !memcmp(p+8,(uint8_t[4]){0},4) ||
                   !memcmp(p+12,(uint8_t[4]){0},4))plausible=false;
            }
            if(plausible)return SD_NO_CHANGE;
        }
    }
    if(!backend->snapshot(&check) || memcmp(&current,&check,sizeof current)) return SD_NO_CHANGE;
    if(!backend->commit(original->mbr) || !backend->snapshot(&check) ||
       memcmp(original,&check,sizeof check)) return SD_UNKNOWN;
    return SD_VERIFIED;
}
