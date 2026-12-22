#include "metadata.h"
static bool emit_meta(void *ctx,const void *p,size_t n)
{
    return httpd_resp_send_chunk(ctx,p,n)==ESP_OK;
}
static bool receive_archive(void *ctx,uint8_t *p,size_t n)
{
    while(n){
        int got=httpd_req_recv(ctx,(char *)p,n>2048?2048:n);
        if(got<=0)return false;
        n-=got;p+=got;
    }
    return true;
}
static esp_err_t h_tools(httpd_req_t *req)
{
    if(atomic_load(&job_phase)==RUNNING || inspect_required)
        return send_result(req,false,"Check job status and inspect the card",-1);
    char q[60];
    if(httpd_req_get_url_query_str(req,q,sizeof q)!=ESP_OK)
        return send_result(req,false,"Missing operation",-1);
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    if(recovery_only && strncmp(q,"RESTORE-ORIGINAL&",17) && strncmp(q,"REPAIR-DOS&",11))
        return send_result(req,false,"Inspect DOS or restore the verified original",-1);
    if(!strcmp(q,"backup")){
        httpd_resp_set_type(req,"application/octet-stream");
        httpd_resp_set_hdr(req,"Content-Disposition","attachment; filename=dos.tlmd");
        if(!tool_backup(emit_meta,req))return ESP_FAIL;
        return httpd_resp_send_chunk(req,NULL,0);
    }
    if(!strcmp(q,"verify")){
        archive *a=meta_import(receive_archive,req,req->content_len);
        if(!a)return ESP_FAIL;
        bool ok=tool_verified(a);
        meta_free(a);
        if(!ok)return send_result(req,false,"Archive changed or expired",-1);
        return send_json(req,tool_eligible()?"{\"ok\":true,\"scan\":true}":"{\"ok\":true,\"scan\":false}");
    }
    if(!strncmp(q,"scan=",5)){
        char *end;
        unsigned long offset=strtoul(q+5,&end,10);
        if(end==q+5 || *end || offset>=4096)return ESP_FAIL;
        unsigned next=0;
        const char *err=tool_scan(offset,&next);
        if(err)return send_result(req,false,err,-1);
        edge_report(s_json,sizeof s_json);
        return send_json(req,s_json);
    }
#ifdef TL_MBR_WRITE
    char *tag=strchr(q,'&');
    char expected[16];
    snprintf(expected,sizeof expected,"&id=%08x",job_next);
    if(!job_next || !tag || strcmp(tag,expected))return ESP_FAIL;
    *tag=0;
    if(!strcmp(q,"REPAIR-DOS")){
        archive *a=meta_import(receive_archive,req,req->content_len);
        if(!a)return ESP_FAIL;
        return submit_job(req,a,NULL,false,false);
    }
    bool restore=!strcmp(q,"RESTORE-ORIGINAL");
    bool consent=!strcmp(q,"CREATE-WITH-DATA");
    if((restore && req->content_len==512) ||
       ((consent || !strcmp(q,"CREATE-16-GIB")) && req->content_len>512)){
        uint8_t original[512];
        if(!receive_archive(req,original,512))return ESP_FAIL;
        archive *a=restore?NULL:meta_import(receive_archive,req,req->content_len-512);
        if(!restore && !a)return ESP_FAIL;
        return submit_job(req,a,original,restore,consent);
    }
#endif
    return send_result(req,false,"Read-only build",-1);
}
