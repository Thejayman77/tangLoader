// Included after sd_start and sd_poll. Do not infer a result from silence.
typedef struct {
    uint32_t total;
    uint16_t reads,writes;
    int phase,value,gen;
    int64_t deadline;
    bool started;
} check_view;
static check_view view;
static int sectors_at(unsigned a){
    int hi=shell_creg_r8(a+1),lo=shell_creg_r8(a);
    return hi>=0 && lo>=0 && shell_creg_r8(a+1)==hi ? hi*256+lo : -1;
}
static osd_action_t check_tick(void)
{
    int g,f;
    if(!sd_sample(&g,&f))return OSD_NONE;
    if((f&0xbf)!=1){
        // A controller restart may have interrupted the release itself.
        view.started=false;
        sd_start(OSD_EXIT);
        return OSD_NONE;
    }
    int phase=shell_creg_r8(0xb65),v=shell_creg_r8(0xb64);
    int r=sectors_at(0xb60),w=sectors_at(0xb16);
    if(phase<0 || phase>7 || v<0 || r<0 || w<0 ||
       shell_creg_r8(0xb65)!=phase || (phase && shell_creg_r8(0xb66)!=g))return OSD_NONE;
    if(phase==7){
        view.started=false;
        sd_start(OSD_RESET);
        return OSD_NONE;
    }
    if(!view.started || view.gen!=g)view=(check_view){.started=true,.gen=g,.phase=-1};
    int64_t now=esp_timer_get_time();
    if(view.phase==phase && view.value==v && view.reads==r && view.writes==w){
        if(now>=view.deadline && !sd_job.stalled){
            memset(&sd_job,0,sizeof sd_job);
            sd_job.action=OSD_EXIT;sd_job.panic=true;sd_job.stalled=true;
            sd_failure(false);
        }
        return OSD_NONE;
    }
    if(sd_job.stalled)memset(&sd_job,0,sizeof sd_job);
    view.total+=(uint16_t)(r-view.reads)+(uint16_t)(w-view.writes);
    view.reads=r;view.writes=w;view.phase=phase;view.value=v;
    view.deadline=now+10000000;
    char text[40];
    for(int i=0;i<ROWS;i++)put(i,0,"",A_BODY,COLS);
    put(0,0," Linux storage",A_TITLE,COLS);
    put(3,0," Checking files... Please wait",A_NAME,COLS);
    if(phase>=2)snprintf(text,sizeof text," Pass %d of 5   %d%%",phase-1,v);
    else snprintf(text,sizeof text,"%s",phase?" Checking journal":" Starting checker");
    put(5,0,text,A_BODY,COLS);
    snprintf(text,sizeof text," %lu sectors processed",(unsigned long)view.total);
    put(7,0,text,A_BODY,COLS);
    if(!flush() || !shell_cmd(SH_CORE_CTRL,CTRL_SHOW,NULL))view.phase=-1;
    return OSD_NONE;
}
