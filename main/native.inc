#include "journal.h"
#include "portable.h"

static sd_snapshot initial, current;
static bool native_snapshot(sd_snapshot *s,const uint8_t expected[16],uint32_t capacity)
{
    static uint8_t buf[512];
    memset(s,0,sizeof *s);
    s->sectors=capacity;
    if(journal_pending() || capacity<3 || !sd_extent_identity(s->cid) ||
       memcmp(s->cid,expected,16) || !sd_native_read(0,s->mbr))return false;
    sd_layout p=sd_plan(s);
    if(!p.installed || !sd_native_read(p.start[0],s->boot) ||
       !portable_volumes(s,sd_native_read))return false;
    if(!sd_native_read(1,buf) || !memcmp(buf,"EFI PART",8) ||
       !sd_native_read(capacity-1,buf) || !memcmp(buf,"EFI PART",8))return false;
    return sd_extent_identity(buf) && !memcmp(buf,expected,16);
}

static bool native_begin(struct extent *e,uint32_t capacity)
{
    e->base=e->count=0;
    if(!native_snapshot(&initial,e->cid,capacity))return false;
    sd_layout p=sd_plan(&initial);
    e->base=p.start[2];
    e->count=p.length[2];
    return true;
}
static bool native_confirm(const struct extent *e)
{
    sd_layout p=sd_plan(&initial);
    return p.installed && e->base==p.start[2] && e->count==p.length[2] &&
           native_snapshot(&current,e->cid,initial.sectors) &&
           !memcmp(&current,&initial,sizeof current);
}
