#include "manage.h"
static esp_err_t h_partition(httpd_req_t *req)
{
    if(atomic_load(&job_phase)==RUNNING)return send_result(req,false,"Card operation running",-1);
    static sd_report report;
    sd_inspect(&report);
    if(report.lines[9][0] || !strcmp(report.lines[0],"SDHC/SDXC identity or read check failed")){
        recovery_only=strncmp(report.lines[9],"DOS mounted.",12)!=0;
        inspect_required=false;
    }
    if(!report.lines[9][0])return send_result(req,false,report.lines[0],-1);
    /* All rows here are fixed ASCII labels with numeric fields only. */
    _Static_assert(sizeof s_json >= 10*64+1024+64,"partition JSON capacity");
    int n=snprintf(s_json,sizeof s_json,"{\"ok\":true,\"rows\":[");
    for(int i=0;i<10;i++) n+=snprintf(s_json+n,sizeof s_json-n,"%s\"%s\"",i?",":"",report.lines[i]);
    n+=snprintf(s_json+n,sizeof s_json-n,"],\"backup\":\"");
    if(report.saved) for(int i=0;i<512;i++) n+=snprintf(s_json+n,sizeof s_json-n,"%02x",report.sector[i]);
    strcpy(s_json+n,"\"}");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    return send_json(req,s_json);
}
