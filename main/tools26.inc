#include "metadata.h"
#include "esp_timer.h"
/* Called only on the single HTTP server task. The menu's inspector has
 * separate storage. Release ops between edge chunks and all network I/O. */
static size_t saved_size;
static uint8_t saved_sha[32];
static TL_SCRATCH struct sd_ticket ticket;
static unsigned examined;
static int64_t valid_until;
static region_result edge_state;
static bool verified;
#ifdef TL_MBR_WRITE
static enum phase outcome;
static bool mount_failed;
enum phase tool_outcome(void){return outcome;}
bool tool_mount_failed(void){return mount_failed;}
#endif

static bool start_tool(void)
{
    char why[80];
    if(!ops_session_begin(why,sizeof why))return false;
    if(lease_active() || lease_dirty()){ops_session_end();return false;}
    uint32_t st;
    shell_reset_state();
    if(!shell_present(NULL) || shell_version()<4 ||
       !shell_cmd(SH_STATUS,0,&st) || (st>>24)!=1){
        ops_session_end();
        return false;
    }
    if(sd_init(NULL))return true;
    spi_cfg(1,255);
    ops_session_end();
    return false;
}
static bool end_tool(bool ok)
{
    bool released=spi_cfg(1,255);
    ops_session_end();
    return released && ok;
}
static bool unchanged(void)
{
    static TL_SCRATCH sd_snapshot check;
    return capture(&check) && !memcmp(&check,&ticket.approved,sizeof check);
}
static bool meta_fetch(uint32_t lba,uint8_t *out)
{
    if(lba==0 || lba==sd_plan(&ticket.approved).start[0])return read_checked(lba,out);
    return fetch_edge(lba,out);
}
void tool_clear(void)
{
    saved_size=0;
    verified=false;
    examined=0;
    valid_until=0;
    memset(&ticket,0,sizeof ticket);
}
#include "repair.inc"
bool tool_backup(meta_sink out,void *ctx)
{
    tool_clear();
    if(!start_tool())return false;
    sd_snapshot *s=&ticket.approved;
    archive *copy=NULL;
    if(capture(s) && sd_dos(s) && unchanged() && (!sd_plan(s).eligible || preserve(s)))
        copy=meta_build(s,meta_fetch);
    bool ok=end_tool(copy && unchanged()) && meta_hash(copy,saved_sha) && meta_send(copy,out,ctx);
    if(ok){
        saved_size=meta_size(copy);
        valid_until=esp_timer_get_time()+600000000LL;
    }
    meta_free(copy);
    return ok;
}
bool tool_matches(const archive *a){
    uint8_t hash[32];
    return a && saved_size && esp_timer_get_time()<=valid_until &&
           saved_size==meta_size(a) && meta_hash(a,hash) && !memcmp(saved_sha,hash,32);
}
bool tool_verified(const archive *a){
    if(!tool_matches(a) || !receipt(&ticket.approved,saved_sha,true)){tool_clear();return false;}
    ticket.archive_verified=verified=true;
    valid_until=esp_timer_get_time()+600000000LL;
    return true;
}
bool tool_eligible(void){return verified && sd_plan(&ticket.approved).eligible;}
typedef struct {
    unsigned zero,ff,other,lba[4];
    char hex[2][33];
} edge_counts;
static edge_counts edges[2];

static void observe_sector(unsigned index,unsigned lba,const uint8_t *p)
{
    edge_counts *e=&edges[index/2048];
    unsigned k=1;
    while(k<512 && p[k]==p[0])k++;
    if(k==512 && !p[0])e->zero++;
    else if(k==512 && p[0]==255)e->ff++;
    else{
        if(e->other<4)e->lba[e->other]=lba;
        if(e->other<2)for(int i=0;i<16;i++)
            snprintf(e->hex[e->other]+2*i,3,"%02x",p[i]);
        e->other++;
    }
    if(k!=512 || p[0])edge_state=REGION_DATA;
}
static void format_edge(char *out,size_t n,const edge_counts *e)
{
    snprintf(out,n,"{\"zero\":%u,\"ff\":%u,\"other\":%u,\"lbas\":[%u,%u,%u,%u],\"hex\":[\"%s\",\"%s\"]}",
        e->zero,e->ff,e->other,e->lba[0],e->lba[1],e->lba[2],e->lba[3],e->hex[0],e->hex[1]);
}
void edge_report(char *out,size_t n)
{
    char lo[256],hi[256];
    format_edge(lo,sizeof lo,&edges[0]);
    format_edge(hi,sizeof hi,&edges[1]);
    snprintf(out,n,"{\"ok\":true,\"next\":%u,\"nonzero\":%s,\"edges\":[%s,%s]}",
        examined,tool_nonzero()?"true":"false",lo,hi);
}

const char *tool_scan(unsigned offset,unsigned *next)
{
    /* A client may ask again for the immediately preceding read-only step. */
    if(tool_eligible() && examined && offset==examined-128 && esp_timer_get_time()<=valid_until){
        *next=examined;
        return NULL;
    }
    if(!tool_eligible() || esp_timer_get_time()>valid_until || offset!=examined ||
       examined>=4096 || !start_tool())return "Verify the backup again in the menu";
    if(!offset){edge_state=REGION_BLANK;memset(edges,0,sizeof edges);}
    bool ok=unchanged() && (offset || sd_gpt_clear(&ticket.approved,fetch_edge));
    static uint8_t sector[512];
    for(unsigned i=0;ok && i<128;i++){
        unsigned index=offset+i;
        uint32_t lba=sd_plan(&ticket.approved).proposed+index+(index>=2048?SD_LINUX_LENGTH-4096:0);
        ok=fetch_edge(lba,sector);
        if(!ok)break;
        if(sd_signature(sector)){edge_state=REGION_SIGNATURE;ok=false;break;}
        observe_sector(index,lba,sector);
    }
    uint8_t cid[16];
    if(!end_tool(ok && sd_extent_identity(cid) && !memcmp(cid,ticket.approved.cid,16))){
        tool_clear();
        return edge_state==REGION_SIGNATURE?"Existing filesystem signature. Stopped.":"GPT, changed card or read error. Stopped.";
    }
    *next=examined+=128;
    if(examined==4096)ticket.scan=edge_state;
    return NULL;
}
bool tool_nonzero(void){return edge_state==REGION_DATA;}
#ifdef TL_MBR_WRITE
const char *tool_apply(bool restore,bool consent,const uint8_t original[512],const archive *proof)
{
    outcome=REFUSED;
    mount_failed=false;
    if(!restore && (!verified || examined!=4096 || esp_timer_get_time()>valid_until ||
       consent!=(ticket.scan==REGION_DATA)))return "Backup and full edge scan required";
    if(!restore && !tool_matches(proof))return "Choose the verified metadata archive";
    ticket.proof=proof;
    mbr_status st=mbr_execute(restore?MBR_RESTORE:MBR_CREATE,restore?NULL:&ticket.approved,
                              original,consent,&ticket,restore);
    tool_clear();
    if(st.stale)return "Card changed since backup. Back up again.";
    if(st.result==SD_UNKNOWN){outcome=UNKNOWN;return "Write uncertain. Inspect before any further action."; }
    if(st.result!=SD_VERIFIED)return "Refused. Check card, backup and edge scan.";
    outcome=VERIFIED;
    mount_failed=!st.mounted;
    if(!st.mounted)return "Partition table verified. DOS check failed. Don't start DOS until Inspect passes.";
    return "Partition table verified. DOS mounted. Save a fresh metadata backup.";
}
#endif
