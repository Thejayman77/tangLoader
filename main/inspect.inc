#include "layout.h"
#include "journal.h"
#include "sd.h"

static bool layout_sector(uint32_t lba,uint8_t *data)
{
    static uint8_t again[512];
    return sd_native_read(lba,data) && sd_native_read(lba,again) && !memcmp(data,again,512);
}

static const char *layout_snapshot(sd_snapshot *s,linux_layout *result)
{
    sd_info_t info;
    uint8_t cid[16];
    if(!sd_init(&info))return "Cannot initialize the SD card.";
    s->sectors=info.sectors;
    if(!info.ccs)return "Linux requires an SDHC or SDXC card.";
    if(info.sectors<3)return "Cannot read SD card capacity.";
    const char *error=sd_identity_error(s->cid);
    if(error)return error;
    if(!layout_sector(0,s->mbr))return "Cannot verify the partition table sector.";
    if(!layout_sector(1,s->boot))return "Cannot verify SD sector 1.";
    bool gpt=!memcmp(s->boot,"EFI PART",8);
    if(!layout_sector(info.sectors-1,s->boot))return "Cannot verify the last SD sector.";
    gpt|=!memcmp(s->boot,"EFI PART",8);
    memset(s->boot,0,sizeof s->boot);
    *result=layout_find(s,gpt,layout_sector);
    if(!layout_sector(0,s->boot) || memcmp(s->mbr,s->boot,512))
        return "Cannot confirm the partition table stayed the same.";
    error=sd_identity_error(cid);
    if(error)return error;
    return memcmp(cid,s->cid,16) ? "SD card identity changed during inspection." : NULL;
}

static esp_err_t h_linux_layout(httpd_req_t *req)
{
    static sd_snapshot s;
    linux_layout p={0};
    char msg[180];
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    if(!ops_session_begin(msg,sizeof msg))return send_result(req,false,msg,-1);
    shell_reset_state();
    uint32_t st;
    bool menu=!journal_pending() && !lease_active() && shell_present(NULL) &&
              shell_cmd(SH_STATUS,0,&st) && st>>24==1;
    const char *error="Return to the main menu and finish any pending recovery first.";
    s.sectors=0;
    if(menu){
        error=layout_snapshot(&s,&p);
        if(!shell_cmd(SH_SPI_CFG,(255<<8)|1,NULL))error="Could not release the SD card.";
    }
    /* Only report the initial capacity on failure, never a proposed range.
     * Copy it while the shared snapshot is still protected. */
    uint32_t sectors=s.sectors;
    ops_session_end();
    if(error){
        if(!sectors)return send_result(req,false,error,-1);
        uint32_t tenths=(uint32_t)(((uint64_t)sectors*512+50000000)/100000000);
        snprintf(msg,sizeof msg,"Card reported %u.%u GB. %s%s",(unsigned)(tenths/10),
                 (unsigned)(tenths%10),sectors<=SD_LINUX_LENGTH ?
                 "Too small for Linux. Use a 32 GB or larger card. " : "",error);
        return send_result(req,false,msg,-1);
    }
    const sd_layout *a=&p.table;
    if(!a->valid)memset(&p.table,0,sizeof p.table);
    char out[768];
    int n=snprintf(out,sizeof out,
        "{\"ok\":true,\"sectors\":%u,\"start\":%u,\"length\":%u,\"largest\":%u,"
        "\"message\":\"%s\",\"partitions\":[[%u,%u,%u],[%u,%u,%u],[%u,%u,%u],[%u,%u,%u]]}",
        (unsigned)sectors,(unsigned)p.start,SD_LINUX_LENGTH,(unsigned)p.largest,
        p.reason?p.reason:"16 GiB fits in unallocated space. Contents have not been checked.",
#define ENTRY(i) a->type[i],(unsigned)a->start[i],(unsigned)a->length[i]
        ENTRY(0),ENTRY(1),ENTRY(2),ENTRY(3));
#undef ENTRY
    if(n<0 || (size_t)n>=sizeof out)return send_result(req,false,"Layout report too large",-1);
    return send_json(req,out);
}
