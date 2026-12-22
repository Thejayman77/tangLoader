#include "scratch.h"
#include "ops.h"
#include "journal.h"
#include "manage.h"
#include "backup.inc"

/* Only label an expected change if the saved original reproduces every byte. */
static bool installed_from_original(const sd_snapshot *live)
{
    static TL_SCRATCH sd_snapshot original;
    static uint8_t proposed[512];
    char path[sizeof BACKUP_ROOT+50];
    backup_name(path,live);
    int fd=open(path,O_RDONLY);
    if(fd<0)return false;
    original=*live;
    uint8_t extra;
    bool ok=read(fd,original.mbr,512)==512 && read(fd,&extra,1)==0;
    return close(fd)==0 && ok && sd_propose(&original,proposed) &&
           !memcmp(proposed,live->mbr,512);
}

static bool ecc_zero;
static bool read_checked(uint32_t lba,uint8_t *buf)
{
    ecc_zero=false;
    if(lba>=s_info.sectors || sd_cmd(17,lba,0xff)!=0) return false;
    int token=0xff;
    for(int i=0;i<4096 && token==0xff;i++) token=xfer(0xff);
    /* SD SPI read error token, ECC failure alone or with generic error. */
    ecc_zero=lba==0 && (token==4 || token==5);
    uint8_t wire[2];
    if(token!=0xfe || !read_bytes(buf,512) || !read_bytes(wire,2)) return false;
    uint16_t crc=0;
    for(int i=0;i<512;i++) {
        crc^=(uint16_t)buf[i]<<8;
        for(int j=0;j<8;j++) crc=(crc<<1)^((crc&0x8000)?0x1021:0);
    }
    return crc==(wire[0]<<8|wire[1]);
}

static bool capture(sd_snapshot *s)
{
    memset(s,0,sizeof *s);
    s->sectors=s_info.sectors;
    if(!sd_extent_identity(s->cid) || !read_checked(0,s->mbr)) return false;
    sd_layout p=sd_plan(s);
    if(p.valid && (p.type[0]==11 || p.type[0]==12) && !read_checked(p.start[0],s->boot)) return false;
    if(p.eligible && !portable_volumes(s,read_checked))return false;
    uint8_t end[16];
    return sd_extent_identity(end) && !memcmp(s->cid,end,16);
}

extern bool card_partition_remount(const sd_info_t *info,uint32_t base);

void sd_inspect(sd_report *r)
{
    static TL_SCRATCH sd_snapshot a,b; /* protected by ops session */
    memset(r,0,sizeof *r);
    char (*row)[60]=r->lines;
    if(!ops_session_begin(row[0],60)) return;
    uint32_t st;
    shell_reset_state();
    if(!shell_present(NULL) || shell_version()<4 ||
       !shell_cmd(SH_STATUS,0,&st) || (st>>24)!=1) {
        strcpy(row[0],"Return to the loader menu first");
        goto done;
    }
    bool ok=sd_init(NULL) && capture(&a) && capture(&b) && !memcmp(&a,&b,sizeof a);
    bool dos_ok=ok && sd_dos(&a) && card_partition_remount(&s_info,sd_plan(&a).start[0]);
    if(!spi_cfg(1,255) || !ok) {
        strcpy(row[0],"SDHC/SDXC identity or read check failed");
        goto done;
    }
    if(journal_pending() && (!dos_ok || !journal_inspect(&a))){
        strcpy(row[0],"Unresolved write. Recovery required.");
        strcpy(row[9],"Launch blocked. Use web recovery.");
        goto done;
    }
    sd_layout p=sd_plan(&a);
    snprintf(row[0],60,"Card  %u MiB",(unsigned)(a.sectors/2048));
    if(p.valid) {
        for(int i=0;i<4;i++) {
            if(p.length[i]) snprintf(row[i+1],60,"%d  type %02X   LBA %u   %u MiB",
                i+1,p.type[i],(unsigned)p.start[i],(unsigned)(p.length[i]/2048));
            else snprintf(row[i+1],60,"%d  %s",i+1,i==1?"Empty (reserved for ROMs)":"Empty");
        }
        snprintf(row[5],60,"Trailing space  %u MiB",(unsigned)(p.free_sectors/2048));
        r->saved=preserve(&a);
        if(r->saved) memcpy(r->sector,a.mbr,512);
        strcpy(row[6],r->saved?"Original MBR verified on S3":
            p.installed && installed_from_original(&a)?"Original saved. Only Linux entry added.":
            "Could not verify original MBR. Check backup.");
    }
    strcpy(row[7],p.message);
    if(p.eligible) snprintf(row[8],60,"Proposed LBAs %u to %u",(unsigned)p.proposed,(unsigned)(p.proposed+SD_LINUX_LENGTH-1));
    strcpy(row[9],dos_ok?"DOS mounted. SD card unchanged.":"DOS mount failed or unsupported. Do not boot.");
done:
    ops_session_end();
}
