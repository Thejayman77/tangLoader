#include "metadata.h"
#include "journal.h"
#include <stdatomic.h>
#include "esp_random.h"
/* Single HTTP task owns submissions, ticket and status. While RUNNING,
 * the worker owns the uploaded buffers and tools state exclusively. */
static atomic_int job_phase;
static unsigned job_id,job_next;
static bool inspect_required, recovery_only;
static const char *job_text="No operation submitted";
static unsigned boot_id;
void sd_jobs_init(bool mounted)
{
    do {boot_id=esp_random();} while(!boot_id);
    journal_boot(mounted);
    job_next=0;
    job_id=journal_id();
    inspect_required=journal_pending();
    job_text=!inspect_required?"No operation submitted":journal_action()==REPAIR_DOS?
        "Interrupted DOS repair. Inspect before recovery.":"Interrupted card operation. Inspect before continuing.";
    atomic_store(&job_phase,inspect_required?UNKNOWN:IDLE);
}
static esp_err_t h_sd_status(httpd_req_t *req)
{
    static const char *names[]={"idle","running","verified","refused","unknown"};
    int p=atomic_load(&job_phase);
    while(!job_next || job_next==job_id)job_next=esp_random();
    const char *msg=p==RUNNING?"Keep power connected":job_text;
    snprintf(s_json,sizeof s_json,
        "{\"boot\":\"%08x\",\"id\":\"%08x\",\"next\":\"%08x\",\"state\":\"%s\",\"inspect\":%s,\"msg\":\"%s\"}",
        boot_id,job_id,job_next,names[p],p!=RUNNING && inspect_required?"true":"false",msg);
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    return send_json(req,s_json);
}
#ifdef TL_MBR_WRITE
static struct {
    bool repair,restore,consent;
    uint8_t original[512];
    archive *data;
} work;
static void run_sd_job(void *unused)
{
    (void)unused;
    journal_start(job_id,work.repair?REPAIR_DOS:work.restore?RESTORE_MBR:CREATE_LINUX);
    const char *msg=work.repair?tool_repair(work.data):
        tool_apply(work.restore,work.consent,work.original,work.data);
    meta_free(work.data);
    work.data=NULL;
    job_text=msg;
    int p=tool_outcome();
    if(!journal_finish(p==VERIFIED && !tool_mount_failed())){
        p=UNKNOWN;
        job_text="Unresolved card write. Inspect before continuing.";
    }
    inspect_required=p==UNKNOWN || tool_mount_failed();
    atomic_store(&job_phase,p);
    vTaskDelete(NULL);
}
static esp_err_t submit_job(httpd_req_t *req,archive *a,const uint8_t *original,
                            bool restore,bool consent)
{
    work.repair=!original;
    work.restore=restore;
    work.consent=consent;
    work.data=a;
    if(original)memcpy(work.original,original,512);
    job_id=job_next;
    job_next=0;
    atomic_store(&job_phase,RUNNING);
    if(xTaskCreate(run_sd_job,"sd_job",12288,NULL,4,NULL)!=pdPASS){
        meta_free(a);
        work.data=NULL;
        job_text="Could not start card operation";
        atomic_store(&job_phase,REFUSED);
    }
    return h_sd_status(req);
}
#endif
