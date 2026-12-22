/* Read-only bench policy. No background operation may acquire a hold. */
static bool trial_hold(void)
{
    if (shell_version() < 3 || shell_creg_r8(0xb10)!=0x53 || shell_creg_r8(0xb13)!=2 ||
        !shell_cmd(SH_CORE_CTRL,1,NULL)) return false;
    int64_t deadline = esp_timer_get_time()+750000;
    do {
        int status = shell_creg_r8(0xb12);
        if (status < 0 || esp_timer_get_time() >= deadline) return false;
        if ((status & 0xb)==1) return true;
        vTaskDelay(1);
    } while (esp_timer_get_time() < deadline);
    return false;
}

static bool trial_seal(const struct extent *e,const check_image *proof)
{
    uint8_t cid[16];
    if ((proof && (proof->base!=e->base || proof->count!=e->count)) ||
        !native_confirm(e) || !sd_extent_identity(cid) || memcmp(cid,e->cid,16) ||
        !shell_creg_w8(0xb10,0) || shell_creg_r8(0xb11)!=0) return false;
    for (unsigned i=0; i<24; i++) {
        uint8_t value = i>=8 ? cid[i-8] :
            (uint8_t)((i<4 ? e->base : e->count) >> (24 - 8*(i%4)));
        if (!shell_creg_w8(0xb11,value)) return false;
    }
    const uint8_t seal=0xa3;
    if (shell_creg_r8(0xb11)!=24 || journal_pending()) return false;
    if(proof){
        if(!session_check_stage(cid,proof))return false;
        return shell_creg_w8(0xb12,0xa5) && shell_creg_r8(0xb12)==9;
    }
    return shell_creg_w8(0xb12,seal) &&
           shell_creg_r8(0xb12)==9;
}
