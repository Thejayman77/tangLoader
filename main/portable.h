#pragma once
#include "sdplan.h"
#include <string.h>
static inline bool portable_extent(uint32_t base,uint32_t count)
{
    return base && !(base%8192) && count==SD_LINUX_LENGTH &&
           (uint64_t)base+count<=UINT32_MAX;
}

// Entry 1 is already captured. Validate every other filesystem against
// its own entry without changing the authorization snapshot.
static inline bool portable_volumes(const sd_snapshot *s,bool (*read_sector)(uint32_t,uint8_t *))
{
    sd_layout a=sd_plan(s);
    if(!sd_dos(s))return false;
    for(int i=1;i<4;i++){
        if(!a.type[i] || (i==2 && a.installed))continue;
        sd_snapshot tmp=*s;
        memcpy(tmp.mbr+446,s->mbr+446+i*16,16);
        memset(tmp.mbr+446+i*16,0,16);
        if(!read_sector(a.start[i],tmp.boot) || !sd_dos(&tmp))return false;
    }
    return true;
}
