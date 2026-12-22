// One deadline for the full mailbox request, including all probe commands.
// Only NAK can extend the normal transfer. Never replay the command wrapper.
static int64_t start56,budget74;
static unsigned pos57,code57,pid57,len57,tog57,tries57;
static const char *why57;
static unsigned naks56,op56,peak56;
static const char *stage56;
char fault56[128], first73[128];
unsigned faults73;
unsigned max_naks56, max_wait56, transient58;
static void begin56(void)
{
    start56=esp_timer_get_time();budget74=1200000;
    naks56=usb53_naks;
    op56=0;
    stage56="probe";
    pos57=code57=pid57=len57=tog57=tries57=0;
    why57="probe";
}
static void finish56(bool failed)
{
    unsigned count=usb53_naks-naks56;
    unsigned elapsed=(unsigned)((esp_timer_get_time()-start56)/1000);
    if(count>max_naks56)max_naks56=count;
    if(peak56>max_wait56)max_wait56=peak56;
    peak56=0;
    if(failed){
        snprintf(fault56,sizeof fault56,"op=%02x stage=%s naks=%u elapsed_ms=%u at=%u rc=%u pid=%02x n=%u tog=%u tries=%u %s",
                 op56,stage56,count,elapsed,pos57,code57,pid57,len57,tog57,tries57,why57);
        if (!faults73) memcpy(first73,fault56,sizeof first73);
        faults73++;
        logf_("USB storage %s",fault56);
    }
}
// One uninterrupted BOT command. The manual dev/ep/len registers are
// independent of HID polling. Always reload them after the CBW.
static bool in_configured,status56;
static int bulk_in53(bool toggle, uint8_t endpoint, uint8_t *data, int *pid)
{
    why57="setup";
    tog57=toggle;
    code57=pid57=len57=0;
    const uint8_t hdr[] = {s_cur_addr, endpoint, 0};
    if (!in_configured) {
        if (!shell_creg_write(R_DEV,hdr,sizeof hdr)) return -1;
        in_configured=true;
    }
    int retries=0;
    int64_t start=esp_timer_get_time();
    for (;;) {
        why57="issue";
        // Back off only for probe/read IN packets. Leave writable
        // operations and their status phases on the reviewed path.
        if ((op56==0x12 || op56==0x28) && (retries || tries57>=4)) {
            vTaskDelay(1);
            if (esp_timer_get_time()-start56>=budget74) {
                stage56="IN-deadline";
                return -1;
            }
        }
        tries57++;
        if (!shell_creg_w8(R_XFER,(toggle?128:0)|X_IN)) return -1;
        uint8_t status[9];
        why57="poll";
        int64_t sent=esp_timer_get_time();
        for (;;) {
            // RESULT is sampled first, followed by RXLEN and the saved PID.
            // If the transfer finished mid-sample discard the entire snapshot.
            if (!shell_creg_block_read(R_RESULT,status,sizeof status)) return -1;
            if (status[0]&128) break;
            if (esp_timer_get_time()-sent>=50000) return -1;
        }
        int rc=status[0]&15;
        code57=rc;pid57=status[8];len57=status[1];
        why57="response";
        if (rc==RC_NAK) {
            retries=0;
            usb53_naks++;
            int64_t now=esp_timer_get_time();
            unsigned ms=(unsigned)((now-start)/1000);
            if(ms>peak56)peak56=ms;
            if(now-start56>=budget74){
                stage56=(status56)?"status-NAK":"data-NAK";
                return -1;
            }
            continue;
        }
        if ((rc==RC_TIMEOUT || rc==RC_CRC) && retries++<2) {s.retries++;transient58++;continue;}
        if (rc!=RC_OK || status[1]>64) return -1;
        why57="buffer";
        *pid=status[8];
        if (status[1] && !shell_creg_block_read(R_RXBUF,data,status[1])) return -1;
        return status[1];
    }
}
