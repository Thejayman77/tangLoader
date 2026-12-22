#include "journal.h"
#include <stdatomic.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#ifndef JOURNAL_ROOT
#define JOURNAL_ROOT "/cores"
#endif
#define FINAL JOURNAL_ROOT "/sd-job.v1"
#define TEMP JOURNAL_ROOT "/sd-job.tmp"
typedef struct {
    uint32_t magic,id,action;
    sd_snapshot target;
    uint8_t before[512];
    uint32_t crc;
} record;
static record saved,candidate,check;
static atomic_bool active,pending=true;
static bool valid,armed,rechecked;
static unsigned next_id,next_action;
static uint32_t checksum(const record *r)
{
    const uint8_t *p=(const uint8_t *)r;
    uint32_t c=~0u;
    for(size_t i=0;i<offsetof(record,crc);i++){
        c^=p[i];
        for(unsigned j=0;j<8;j++)c=(c>>1)^((c&1)?0xedb88320u:0);
    }
    return ~c;
}
static bool read_record(const char *path,record *r)
{
    int fd=open(path,O_RDONLY);
    if(fd<0)return false;
    uint8_t extra;
    bool ok=read(fd,r,sizeof *r)==sizeof *r && read(fd,&extra,1)==0;
    return close(fd)==0 && ok && r->magic==0x53444a31 && r->id &&
        r->action>=CREATE_LINUX && r->action<=REPAIR_DOS && checksum(r)==r->crc;
}
void journal_boot(bool mounted)
{
    pending=true;
    active=false;armed=valid=false;
    next_id=next_action=0;
    if(!mounted)return;
    int fd=open(FINAL,O_RDONLY);
    if(fd<0){if(errno==ENOENT)pending=false;return;}
    if(close(fd))return;
    valid=read_record(FINAL,&saved);
}
bool journal_pending(void){return pending;}
unsigned journal_id(void){return valid?saved.id:0;}
unsigned journal_action(void){return valid?saved.action:0;}
void journal_start(unsigned id,unsigned action)
{
    active=true;armed=rechecked=false;
    next_id=id;next_action=action;
}
bool journal_recoverable(const sd_snapshot *s)
{
    rechecked=pending && valid && next_action!=CREATE_LINUX &&
        (saved.action==REPAIR_DOS)==(next_action==REPAIR_DOS) &&
        saved.target.sectors==s->sectors && !memcmp(s->cid,saved.target.cid,16) &&
        !memcmp(s->boot,saved.target.boot,512);
    return !pending || rechecked;
}
bool journal_uncertain(void){return armed;}
bool journal_arm(const sd_snapshot *s,const uint8_t target[512])
{
    if(!next_id || !next_action || !s || !target)return false;
    if(pending && (!valid || memcmp(saved.target.cid,s->cid,16) ||
       saved.target.sectors!=s->sectors || memcmp(saved.target.boot,s->boot,512) ||
       (saved.action==REPAIR_DOS)!=(next_action==REPAIR_DOS) ||
       next_action==CREATE_LINUX))return false;
    if(armed)return next_action==REPAIR_DOS && saved.id==next_id;
    candidate.magic=0x53444a31;candidate.id=next_id;candidate.action=next_action;
    candidate.target=*s;
    memcpy(candidate.before,s->mbr,512);
    memcpy(candidate.target.mbr,target,512);
    candidate.crc=checksum(&candidate);
    if(unlink(TEMP) && errno!=ENOENT)return false;
    int fd=open(TEMP,O_CREAT|O_EXCL|O_WRONLY,0600);
    if(fd<0)return false;
    bool ok=write(fd,&candidate,sizeof candidate)==sizeof candidate && fsync(fd)==0;
    if(close(fd) || !ok || !read_record(TEMP,&check) ||
       memcmp(&candidate,&check,sizeof check) || rename(TEMP,FINAL)){
        unlink(TEMP);return false;
    }
    pending=true;
    armed=true;
    valid=read_record(FINAL,&saved) && !memcmp(&candidate,&saved,sizeof saved);
    return valid;
}
static bool clear_record(void)
{
    if(!valid || unlink(FINAL))return false;
    valid=armed=false;
    pending=false;
    return true;
}
static bool resolve_record(bool verified)
{
    if(!pending)return true;
    if(!verified || !valid)return false;
    if(!armed && !rechecked)return false;
    return clear_record();
}
bool journal_finish(bool verified){bool ok=resolve_record(verified);active=false;return ok;}
bool journal_inspect(const sd_snapshot *s)
{
    if(!pending)return true;
    /* A mount alone cannot prove an interrupted multi-sector repair completed. */
    if(active || !valid || saved.action==REPAIR_DOS || !sd_dos(s) ||
       memcmp(s->cid,saved.target.cid,16) || s->sectors!=saved.target.sectors ||
       memcmp(s->boot,saved.target.boot,512))return false;
    bool target=!memcmp(s->mbr,saved.target.mbr,512);
    bool old=saved.action==CREATE_LINUX && !memcmp(s->mbr,saved.before,512);
    return (target || old) && clear_record();
}
