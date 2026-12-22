#include "metadata.h"
#include "journal.h"
static TL_SCRATCH sd_snapshot job_before;
#include "table_recovery.h"
extern bool card_partition_remount(const sd_info_t *info,uint32_t base);

static uint8_t expected_cid[16];
static bool requested_write,allow_ecc,saw_ecc,saw_data;
static bool write_table(const uint8_t *sector)
{
    uint8_t cid[16];
    static uint8_t verify[512];
    if(requested_write || !s_info.ccs || !journal_arm(&job_before,sector) || !shell_buf_write(0,sector,512) ||
       !sd_extent_identity(cid) || memcmp(expected_cid,cid,16) ||
       !shell_buf_read(0,verify,512) || memcmp(verify,sector,512)) return false;
    requested_write=true;
    sc_clear();
    /* No retries, no variable LBA, no reinitialization after the final CMD10. */
    if(sd_cmd(24,0,0xff)!=0) return false;
    uint32_t response;
    bool sent=shell_cmd(SH_SD_WRBLK,0,&response);
    return wait_not_busy(1000) && sent;
}

static bool fetch_edge(uint32_t lba,uint8_t data[512])
{
    static uint8_t other[512];
    if((lba&31)==0) vTaskDelay(1);
    /* Accelerated block reads discard CRC. Require matching independent
     * transfers here. The control sectors use raw CRC-checked CMD17. */
    if(lba==1 || lba==s_info.sectors-1) return read_checked(lba,data);
    return card_read(lba,data) && card_read(lba,other) && !memcmp(data,other,512);
}

static uint32_t dos_lba;
static bool recovery_record(sd_snapshot *,bool);
static bool table_snapshot(sd_snapshot *s)
{
    uint8_t end[16];
    memset(s,0,sizeof *s);
    s->sectors=s_info.sectors;
    if(!sd_extent_identity(s->cid))return false;
    if(!read_checked(0,s->mbr)){
        if(!allow_ecc || requested_write || !ecc_zero || saw_data)return false;
        saw_ecc=true;
    }else{
        if(saw_ecc && !requested_write)return false;
        saw_data=true;
    }
    // A torn MBR cannot supply a trusted boot sector address.
    if(allow_ecc){
        static TL_SCRATCH sd_snapshot saved_table;
        saved_table=*s;
        if(!recovery_record(&saved_table,false))return false;
        dos_lba=sd_plan(&saved_table).start[0];
    }else dos_lba=sd_plan(s).start[0];
    return dos_lba>=2 && read_checked(dos_lba,s->boot) &&
           (allow_ecc || portable_volumes(s,read_checked)) &&
           sd_extent_identity(end) && !memcmp(s->cid,end,16);
}

static bool backup_exists(const sd_snapshot *s)
{
    char path[sizeof(BACKUP_ROOT)+50];
    backup_name(path,s);
    int fd=open(path,O_RDONLY);
    return fd>=0 && matches_backup(fd,s);
}

/* Persist the approved CID, capacity, DOS boot sector and MBR before any
 * write. Recovery can reconstruct the original even after a power cycle. */
static bool recovery_record(sd_snapshot *s,bool create)
{
    static TL_SCRATCH sd_snapshot check;
    char path[sizeof(BACKUP_ROOT)+50],tmp[sizeof path];
    backup_name(path,s);
    size_t pos=strlen(path)-4;
    strcpy(path+pos,".v1");
    strcpy(tmp,path);
    strcpy(tmp+pos,".new");
    if(unlink(tmp) && errno!=ENOENT) return false;
    int fd=open(path,O_RDONLY);
    bool staging=false;
    if(fd<0){
        if(errno!=ENOENT || !create) return false;
        fd=open(tmp,O_WRONLY|O_CREAT|O_EXCL,0600);
        if(fd<0) return false;
        bool ok=write(fd,s,sizeof *s)==sizeof *s && fsync(fd)==0;
        if(close(fd) || !ok) goto failed;
        fd=open(tmp,O_RDONLY);
        if(fd<0) goto failed;
        staging=true;
    }
    uint8_t extra;
    bool valid=read(fd,&check,sizeof check)==sizeof check && read(fd,&extra,1)==0;
    if(close(fd) || !valid || !sd_plan(&check).eligible ||
       memcmp(s->cid,check.cid,16) || !backup_exists(&check) ||
       (create && memcmp(s,&check,sizeof check))) goto failed;
    if(staging && rename(tmp,path)) goto failed;
    if(!create) *s=check;
    return true;
failed:
    unlink(tmp);
    return false;
}

mbr_status mbr_execute(mbr_action action,const sd_snapshot *approved,
                       const uint8_t off_card[512],bool accept_data,
                       const struct sd_ticket *ticket,bool restore_confirmed)
{
    static TL_SCRATCH sd_snapshot current,record;
    static const sd_backend backend={table_snapshot,backup_exists,write_table};
    mbr_status status={SD_NO_CHANGE,REGION_IO,false,false};
    char msg[80];
    if((action!=MBR_CREATE && action!=MBR_RESTORE) || !off_card ||
       (action==MBR_CREATE && !approved) ||
       (approved && (!sd_plan(approved).eligible || memcmp(approved->mbr,off_card,512)))) return status;
    if(action==MBR_RESTORE && !restore_confirmed)return status;
    if(action==MBR_CREATE && (!ticket || !ticket->archive_verified ||
       memcmp(approved,&ticket->approved,sizeof *approved) ||
       (ticket->scan!=REGION_BLANK && !(ticket->scan==REGION_DATA && accept_data))))return status;
    if(!ops_session_begin(msg,sizeof msg)) return status;
    uint32_t st;
    shell_reset_state();
    if(!shell_present(NULL) || shell_version()<4 || !shell_cmd(SH_STATUS,0,&st) ||
       (st>>24)!=1) goto end;
    if(lease_active() || lease_dirty())goto end;
    requested_write=saw_ecc=saw_data=false;
    allow_ecc=action==MBR_RESTORE;
    if(!sd_init(NULL) || !table_snapshot(&current)) goto release;
    if(!approved){
        record=current;
        if(!recovery_record(&record,false) || memcmp(record.mbr,off_card,512)) goto release;
        approved=&record;
    }
    if(memcmp(current.cid,approved->cid,16) || current.sectors!=approved->sectors ||
       memcmp(current.boot,approved->boot,512) || !backup_exists(approved)) goto release;
    if(!journal_recoverable(&current))goto release;
    job_before=current;
    memcpy(expected_cid,approved->cid,16);
    if(action==MBR_CREATE) {
        if(memcmp(&current,approved,sizeof current)) goto release;
        if(!meta_fresh(ticket->proof,fetch_edge)){status.stale=true;goto release;}
        status.scan=sd_edges(approved,fetch_edge,64);
        if(status.scan!=REGION_BLANK && !(status.scan==REGION_DATA && ticket->scan==REGION_DATA && accept_data)) goto release;
        record=*approved;
        if(!recovery_record(&record,true)) goto release;
        status.result=sd_create(approved,&backend);
    } else {
        if(approved!=&record){
            record=current;
            if(!recovery_record(&record,false) || memcmp(&record,approved,sizeof record)) goto release;
        }
        if(!sd_gpt_clear(approved,fetch_edge)) goto release;
        status.result=sd_restore(approved,&backend);
    }
    if(status.result==SD_VERIFIED)
        status.mounted=card_partition_remount(&s_info,dos_lba);
release:
    if(!spi_cfg(1,255) && requested_write) status.result=SD_UNKNOWN;
end:
    ops_session_end();
    return status;
}
