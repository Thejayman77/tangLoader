// Registered through h_guarded, with the normal host, origin and write checks.
static esp_err_t recovery_page(httpd_req_t *req)
{
    static unsigned window,issued;
    static char challenge[33];
    unsigned now=(unsigned)(esp_timer_get_time()/1000),n=silent_offer(now);
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    if(!n)return httpd_resp_send_err(req,HTTPD_403_FORBIDDEN,"Recovery unavailable");
    if(req->method==HTTP_GET){
        httpd_resp_set_type(req,"text/html");
        return httpd_resp_sendstr(req,
        "<!doctype html><meta charset=utf-8><title>Linux recovery</title>"
        "<h2>Linux is not responding</h2><button id=w>Review recovery options</button>"
        "<section hidden id=s><p>Forcing the menu to load can lose files or damage Linux storage. "
        "Linux storage will require a check.</p><button id=f>Force exit and load menu</button></section>"
        "<p id=m></p><script>let key;async function post(body){let r=await fetch('/api/linux-recovery',"
        "{method:'POST',headers:{'X-TangLoader':'1'},body});if(!r.ok)throw Error();return r.text()}"
        "w.onclick=async()=>{w.disabled=true;try{key=await post('warn');s.hidden=false}"
        "catch{m.textContent='Unavailable. Reload to check again.'}};"
        "f.onclick=async()=>{f.disabled=true;try{m.textContent=await post(key)}"
        "catch{m.textContent='Outcome unconfirmed. Check the unit before continuing.'}}</script>");
    }
    char body[33]={0};
    if(req->content_len!=4 && req->content_len!=32)
        return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Invalid action");
    for(size_t i=0;i<req->content_len;){
        int k=httpd_req_recv(req,body+i,req->content_len-i);
        if(k<=0)return ESP_FAIL;
        i+=k;
    }
    httpd_resp_set_type(req,"text/plain");
    if(req->content_len==4 && !memcmp(body,"warn",4)){
        for(int i=0;i<4;i++)snprintf(challenge+8*i,9,"%08lx",(unsigned long)esp_random());
        window=n;issued=now;
        return httpd_resp_sendstr(req,challenge);
    }
    bool ok=window==n && now-issued<30000 && !memcmp(body,challenge,32);
    window=0;
    char msg[96];
    if(!ok || !ops_silent_menu(n,msg,sizeof msg))
        return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Recovery not confirmed");
    return httpd_resp_sendstr(req,"Menu restored. Linux storage needs a check.");
}

// Unlike forced recovery, this route is behind ordinary web admission.
// It cannot load a core or access a card. It can only schedule a new check.
static esp_err_t manual_page(httpd_req_t *req)
{
    static uint8_t tag[16];
    static unsigned issued;
    static char key[33];
    unsigned now=(unsigned)(esp_timer_get_time()/1000);
    bool confirm=req->method==HTTP_POST;
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    if(confirm){
        char body[32];
        if(!key[0] || now-issued>=30000 || req->content_len!=32)
            return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Confirmation expired");
        for(size_t i=0;i<32;){
            int k=httpd_req_recv(req,body+i,32-i);
            if(k<=0)return ESP_FAIL;
            i+=k;
        }
        bool match=!memcmp(key,body,32);
        key[0]=0;
        if(!match)return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Confirmation expired");
    }
    char msg[96];
    int code=-1;
    if(!ops_session_begin(msg,sizeof msg))
        return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Loader busy");
    bool ok=lease_manual(tag,confirm,&code);
    ops_session_end();
    if(!ok)return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"No matching interrupted or failed check");
    if(confirm)return httpd_resp_sendstr(req,"Check scheduled before the next writable Linux launch.");
    for(int i=0;i<4;i++)snprintf(key+8*i,9,"%08lx",(unsigned long)esp_random());
    issued=now;
    char page[768],status[64];
    if(code==255)snprintf(status,sizeof status,"No final result");
    else snprintf(status,sizeof status,"Last reported code %d",code);
    snprintf(page,sizeof page,"<!doctype html><meta charset=utf-8><title>Linux check</title>"
        "<h2>Linux storage needs a check</h2><p>%s. Checking again can repair files on disk.</p>"
        "<button id=b>Check again on next Linux launch</button><p id=m></p>"
        "<script>b.onclick=async()=>{b.disabled=true;try{const r=await fetch('/linux-check',"
        "{method:'POST',headers:{'X-TangLoader':'1'},body:'%s'});m.textContent=await r.text()}"
        "catch{m.textContent='Outcome unknown. Reload to check.'}}</script>",status,key);
    httpd_resp_set_type(req,"text/html");
    return httpd_resp_sendstr(req,page);
}
