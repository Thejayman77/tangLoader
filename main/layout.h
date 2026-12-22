#pragma once
#include "sdplan.h"
#include <string.h>

// Read-only inspection. Never pass these results to the legacy writer.
// All extents are half-open. Alignment and sums use 64-bit intermediates.
enum { ALIGN_SECTORS=8192 };
typedef struct {
    sd_layout table;
    uint32_t start, largest;
    const char *reason;
} linux_layout;

static inline bool layout_fat(uint8_t t) { return t==0x0b || t==0x0c; }

// Reuse the platform FAT32 BPB checker on a scratch copy with this entry
// first. The planner reserves the entire partition, even past the BPB total.
static bool layout_boot(sd_snapshot *s, int index)
{
    uint8_t *first=s->mbr+446,*entry=first+16*index;
    if(!index)return sd_dos(s);
    uint8_t tmp[16];
    memcpy(tmp,first,16);memcpy(first,entry,16);memcpy(entry,tmp,16);
    bool ok=sd_dos(s);
    memcpy(entry,first,16);memcpy(first,tmp,16);
    return ok;
}

static linux_layout layout_find(sd_snapshot *s, bool gpt, bool (*read_sector)(uint32_t,uint8_t *))
{
    linux_layout p={.table=sd_plan(s)};
    const sd_layout *a=&p.table;
    if(gpt){p.reason="GPT metadata detected. Only MBR is supported.";return p;}
    if(!a->valid){p.reason="Invalid, overlapping or unsupported partition table.";return p;}
    if(!layout_fat(a->type[0])){p.reason="Partition 1 must be FAT32.";return p;}
    for(int i=0;i<4;i++){
        if(!a->type[i])continue;
        if(a->start[i]<2){p.reason="Partition overlaps reserved sectors.";return p;}
        if(!layout_fat(a->type[i])){
            if(i==2)continue;
            p.reason="Unsupported partition type outside slot 3.";return p;
        }
        if(!read_sector(a->start[i],s->boot)){
            p.reason="FAT32 boot sector could not be read.";return p;
        }
        if(!layout_boot(s,i)){
            p.reason="FAT32 geometry does not match the partition table.";return p;
        }
    }
    if(a->type[2]){
        p.reason=a->type[2]==0x83 ? "Slot 3 already has a Linux-type partition. No new partition proposed."
                                 : "Slot 3 is occupied. Existing partitions will be preserved.";
        return p;
    }
    // Any candidate starts at an aligned partition end. Look at every
    // possible gap after partition 1, independent of MBR entry order.
    uint64_t floor=(uint64_t)a->start[0]+a->length[0];
    for(int i=0;i<4;i++){
        if(!a->length[i])continue;
        uint64_t end=(uint64_t)a->start[i]+a->length[i];
        uint64_t begin=(end+ALIGN_SECTORS-1)/ALIGN_SECTORS*ALIGN_SECTORS;
        if(begin<floor || begin>=s->sectors)continue;
        uint64_t limit=s->sectors;
        for(int j=0;j<4;j++){
            uint64_t left=a->start[j],right=left+a->length[j];
            if(right<=begin)continue;
            if(left<limit)limit=left;
        }
        if(limit<=begin)continue;
        uint32_t room=(uint32_t)(limit-begin);
        if(room>p.largest)p.largest=room;
        if(room>=SD_LINUX_LENGTH && (!p.start || begin<p.start))p.start=(uint32_t)begin;
    }
    if(!p.start)p.reason="No aligned 16 GiB gap after partition 1. FAT32 will not be resized.";
    return p;
}
