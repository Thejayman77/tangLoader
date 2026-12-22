// Include inside osd.c. Called in the serialized menu session only.
// Caller must track the writable grant independently of register reads.
enum save_phase { SD_OFF, SD_WAIT, SD_CANCEL, SD_FAILED, SD_WARN, SD_HOST };
static struct {
    enum save_phase phase;
    osd_action_t action;
    uint8_t gen;
    uint16_t last;
    uint32_t sectors;
    bool progress, panic, stalled;
    int64_t limit;
    bool ready, busy, retry, reboot, uncertain, holding;
} sd_job;

static bool sd_screen(enum save_phase phase, bool busy)
{
    sd_job.phase = phase;
    sd_job.busy = busy;
    sd_job.ready = false;
    for (int i=0; i<ROWS; ++i) put(i,0,"",A_BODY,COLS);
    put(0,0," Linux storage",A_TITLE,COLS);
    if (sd_job.panic && !sd_job.stalled) put(1,0," Linux stopped without saving",A_NAME,COLS);
    if (phase==SD_WARN) {
        put(4,0," Force exit without saving?",A_NAME,COLS);
        put(6,0," Files may be lost or damaged.",A_NAME,COLS);
        put(11,0," A force exit    B back",A_HELP,COLS);
    } else if (phase==SD_FAILED) {
        put(3,0,sd_job.stalled ? " Check stalled. Still waiting." : sd_job.uncertain ? " SD ownership unconfirmed" : " Could not confirm save",A_NAME,COLS);
        if (sd_job.uncertain && !sd_job.panic) put(9,0," A check again",A_HELP,COLS);
        else if (!sd_job.panic && !sd_job.reboot)
            put(9,0," A retry    B cancel",A_HELP,COLS);
        put(11,0," Right for force exit options",A_HELP,COLS);
    } else {
        put(4,0,phase==SD_CANCEL ? " Resuming Linux..." :
                phase==SD_HOST ? " Checking SD ownership..." :
                " Saving files... Please wait",A_NAME,COLS);
    }
    if (phase==SD_WAIT && sd_job.progress) {
        char text[32];
        snprintf(text,sizeof text," %lu sectors saved",(unsigned long)sd_job.sectors);
        put(6,0,text,A_BODY,COLS);
    }
    if (busy) put(7,0," SD card still finishing write",A_NAME,COLS);
    // SHOW hides keys, without PAUSE, so the kernel can finish.
    // After a hold attempt redraw only. Never repeat a hold on a UI refresh.
    return flush() && (sd_job.holding || shell_cmd(SH_CORE_CTRL, CTRL_SHOW, NULL));
}

static bool sd_sample(int *gen, int *flags)
{
    *gen = shell_creg_r8(0xb15);
    *flags = shell_creg_r8(0xb14);
    return *gen >= 0 && *flags >= 0 && *gen == shell_creg_r8(0xb15);
}

static void sd_failure(bool busy)
{
    if (!sd_screen(SD_FAILED,busy)) sd_job.ready=false;
}

static bool sd_progress(void)
{
    int h=shell_creg_r8(0xb17), l=shell_creg_r8(0xb16);
    if (h<0 || l<0 || shell_creg_r8(0xb17)!=h) return false;
    uint16_t current=(h<<8)|l;
    bool changed=sd_job.progress && current!=sd_job.last;
    if (changed) sd_job.sectors+=(uint16_t)(current-sd_job.last);
    sd_job.progress=true;
    sd_job.last=current;
    return changed;
}

static void sd_start(osd_action_t action)
{
    int g,f;
    memset(&sd_job,0,sizeof sd_job);
    sd_job.action=action;
    sd_job.uncertain=true;
    s_mode=M_LIST;
    if (!sd_sample(&g,&f) || !(f&1)) { sd_failure(false); return; }
    sd_job.panic=(f&128)!=0 && !(f&32);
    if (sd_job.panic) sd_job.action=OSD_EXIT;
    sd_job.reboot=(f&32)!=0;
    sd_job.gen=g;
    sd_progress();
    if (!sd_screen(SD_WAIT,f&64)) { sd_failure(false);return; }
    sd_job.uncertain=false;
    if ((f&63)==1) {
        // A transport error does not say whether the FPGA saw this write.
        // Reconcile on the next coherent sample. Never replay a lost command.
        shell_creg_w8(0xb14,g);
        sd_job.gen++;
    } else if ((f&63)==9) {
        sd_screen(SD_CANCEL,false);
    }
    sd_job.limit=esp_timer_get_time()+10000000;
}

// On timeout keep the overlay up. Discard old presses and require release
// at every confirmation boundary. Force can only exit to the menu.
static osd_action_t sd_poll(void)
{
    int g,f;
    if (sd_job.phase==SD_FAILED || sd_job.phase==SD_WARN) {
        uint8_t lv[4], presses[6];
        if (!shell_creg_read(0x024,presses,6) || !shell_creg_read(0x020,lv,4)) return OSD_NONE;
        unsigned held=(lv[0]|lv[1]<<8)|(lv[2]|lv[3]<<8);
        if (!held) {
            if (!sd_job.ready) {
                // Only accept input after an acknowledged screen update.
                sd_job.ready=sd_screen(sd_job.phase,sd_job.busy);
            }
            return OSD_NONE;
        }
        if (!sd_job.ready) return OSD_NONE;
        sd_job.ready=false;
        if (sd_job.phase==SD_WARN) {
            if (held==(1u<<USB_PAD_A)) {
                if (!lease_force()) {sd_failure(false);return OSD_NONE;}
                sd_job.phase=SD_OFF;
                osd_forget();
                return OSD_EXIT;
            }
            if (held==(1u<<USB_PAD_B)) sd_failure(sd_job.busy);
        } else if (held==(1u<<USB_PAD_RIGHT)) {
            sd_screen(SD_WARN,sd_job.busy);
        } else if (sd_job.uncertain && !sd_job.panic && held==(1u<<USB_PAD_A)) {
            if (sd_job.holding) {
                // A fresh, deliberate retry can issue hold only for the
                // same confirmed release. Otherwise just check ownership.
                if (sd_sample(&g,&f) && g==sd_job.gen && (f==5 || f==37))
                    shell_cmd(SH_CORE_CTRL,CTRL_SHOW | 1,NULL);
                sd_job.phase=SD_HOST;
                sd_job.limit=esp_timer_get_time()+750000;
            } else sd_start(sd_job.action);
        } else if (!sd_job.panic && !sd_job.reboot &&
                   (held==(1u<<USB_PAD_A) || held==(1u<<USB_PAD_B))) {
            sd_job.retry=held==(1u<<USB_PAD_A);
            if (!sd_sample(&g,&f) || !(f&1) || (f&160)) {
                sd_job.uncertain=true; sd_failure(false);
            } else if ((f&63)==1) {
                if (sd_job.retry) sd_start(sd_job.action);
                else { sd_job.phase=SD_OFF; osd_close(); }
            } else if (g!=sd_job.gen || !sd_screen(SD_CANCEL,false)) {
                sd_job.uncertain=true;sd_failure(false);
            } else {
                shell_creg_w8(0xb15,g);
                sd_job.limit=esp_timer_get_time()+10000000;
            }
        }
        return OSD_NONE;
    }
    if (sd_job.phase==SD_HOST) {
        int status=shell_creg_r8(0xb12);
        if (status==1 && sd_sample(&g,&f) && g==sd_job.gen && f==0) {
            if (!session_confirm_release()) {sd_failure(false);return OSD_NONE;}
            sd_job.phase=SD_OFF;
            osd_forget();
            return sd_job.action;
        }
        if (esp_timer_get_time()>=sd_job.limit) sd_failure(status>=0 && (status&16));
        return OSD_NONE;
    }
    if (!sd_sample(&g,&f)) {
        if (esp_timer_get_time()>=sd_job.limit) {sd_job.uncertain=true;sd_failure(sd_job.busy);}
        return OSD_NONE;
    }
    if ((f&32) && !sd_job.reboot) {
        sd_job.reboot=true;
        sd_job.gen=g;
        sd_job.phase=SD_WAIT;
    }
    if ((f&128) && !sd_job.reboot && !sd_job.panic) {
        sd_job.panic=true;
        sd_job.action=OSD_EXIT;
        sd_screen(SD_WAIT,f&64);
    }
    if ((f&63)==1 && sd_job.phase==SD_WAIT && (uint8_t)(g+1)==sd_job.gen) {
        sd_failure(false);
        return OSD_NONE;
    }
    if (!(f&1) || g!=sd_job.gen || !!(f&32)!=sd_job.reboot) {
        sd_job.uncertain=true;sd_failure(false);
        return OSD_NONE;
    }
    bool moved=sd_progress();
    if (moved) sd_job.limit=esp_timer_get_time()+10000000;
    if (moved || !!(f&64)!=sd_job.busy) sd_screen(sd_job.phase,(f&64)!=0);
    f&=127;
    if ((f&16) || (sd_job.phase==SD_CANCEL && (f&63)!=9 && f!=1)) {
        sd_failure(f&64);
        return OSD_NONE;
    }
    if (sd_job.phase==SD_CANCEL && f==1) {
        if (sd_job.retry) sd_start(sd_job.action);
        else { sd_job.phase=SD_OFF; osd_close(); }
    } else if (sd_job.phase==SD_WAIT && f==(sd_job.reboot ? 37 : 5)) {
        sd_job.uncertain=true;
        sd_job.holding=true;
        shell_cmd(SH_CORE_CTRL,CTRL_SHOW | 1,NULL);
        sd_job.phase=SD_HOST;
        sd_job.limit=esp_timer_get_time()+750000;
    } else if (esp_timer_get_time()>=sd_job.limit) sd_failure(sd_job.busy);
    return OSD_NONE;
}
