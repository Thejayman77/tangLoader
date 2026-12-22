/* The latest verified download for each CID is the only accepted repair
 * source. The upload cannot supply its own trusted hash or sector list. */
static bool receipt(const sd_snapshot *s,const uint8_t hash[32],bool publish)
{
    char path[sizeof(BACKUP_ROOT)+50],tmp[sizeof path];
    backup_name(path,s);
    size_t pos=strlen(path)-4;
    strcpy(path+pos,".sha");
    strcpy(tmp,path);
    strcpy(tmp+pos,".part");
    if(publish){
        if(unlink(tmp) && errno!=ENOENT)return false;
        int fd=open(tmp,O_CREAT|O_EXCL|O_WRONLY,0600);
        if(fd<0)return false;
        bool ok=write(fd,hash,32)==32 && fsync(fd)==0;
        if(close(fd) || !ok || rename(tmp,path)){unlink(tmp);return false;}
    }
    int fd=open(path,O_RDONLY);
    if(fd<0)return false;
    uint8_t saved[33];
    bool match=read(fd,saved,sizeof saved)==32 && !memcmp(hash,saved,32);
    return !close(fd) && match;
}
#ifdef TL_MBR_WRITE
static uint32_t repair_first,repair_end;
static bool repair_sent;
static bool repair_one(uint32_t lba,const uint8_t *sector)
{
    uint8_t cid[16];
    static uint8_t verify[512];
    if(!s_info.ccs || lba<=repair_first || lba>=repair_end ||
       !journal_arm(&job_before,job_before.mbr) ||
       !shell_buf_write(0,sector,512) || !sd_extent_identity(cid) ||
       memcmp(cid,expected_cid,16) || !shell_buf_read(0,verify,512) ||
       memcmp(verify,sector,512))return false;
    sc_clear();
    repair_sent=true;
    if(sd_cmd(24,lba,0xff)!=0)return false;
    uint32_t response;
    bool ok=shell_cmd(SH_SD_WRBLK,0,&response);
    return wait_not_busy(1000) && ok && read_checked(lba,verify) && !memcmp(verify,sector,512);
}
static bool repair_fetch(uint32_t lba,uint8_t *out)
{
    return lba>=repair_first && lba<repair_end && meta_fetch(lba,out);
}
const char *tool_repair(archive *a)
{
    static TL_SCRATCH sd_snapshot live;
    uint8_t hash[32];
    outcome=REFUSED; mount_failed=false;
    tool_clear();
    if(!a || !meta_hash(a,hash) || !start_tool())return "Archive or menu unavailable";
    repair_sent=false;
    bool ok=capture(&live) && sd_dos(&live) && receipt(&live,hash,false) && journal_recoverable(&live);
    if(ok){
        job_before=live;
        sd_layout l=sd_plan(&live);
        repair_first=l.start[0];
        repair_end=repair_first+l.length[0];
        memcpy(expected_cid,live.cid,16);
        ok=meta_restore(a,&live,repair_fetch,repair_one);
    }
    if(ok)ok=card_partition_remount(&s_info,repair_first);
    if(repair_sent)outcome=UNKNOWN;
    if(!end_tool(ok))return repair_sent?"Repair interrupted or mount failed. Inspect before booting DOS.":
        "Repair refused. Check the latest verified archive, card identity and DOS metadata.";
    outcome=VERIFIED;
    return repair_sent?"DOS metadata repaired and verified.":"DOS metadata already matches.";
}
#endif
