// Only the serialized polling task observes hardware. HTTP gets a short
// lease on this observation, never access to the JTAG link.
#include <stdatomic.h>
static atomic_uint offer, sample_ms;
static unsigned next_offer,first_ms,last_ms;
static bool tracking;
static bool configured_silent(void)
{
    if(!lease_attachable())return false;
    jtag_reset();
    if(gw_idcode()!=GW2AR18_IDCODE)return false;
    uint32_t a=gw_status(),b=gw_status();
    jtag_reset();
    return a==b && a!=UINT32_MAX && (a&GW_STATUS_DONE_FINAL) &&
        !(a&GW_STATUS_EDIT_MODE) && gw_idcode()==GW2AR18_IDCODE;
}
void silent_sample(bool missing,unsigned now)
{
    if(!missing || !configured_silent()){
        tracking=false;offer=0;return;
    }
    if(!tracking || now-last_ms>1000){
        first_ms=now;tracking=true;offer=0;
    }
    sample_ms=last_ms=now;
    if(now-first_ms>=10000 && !offer){
        if(!++next_offer)++next_offer;
        offer=next_offer;
    }
}
unsigned silent_offer(unsigned now)
{
    unsigned n=offer;
    return n && now-sample_ms<=1000 && lease_attachable() ? n : 0;
}
bool silent_confirm(unsigned n,unsigned now)
{
    if(!n || silent_offer(now)!=n)return false;
    if(!configured_silent()){silent_sample(false,now);return false;}
    shell_reset_state();
    if(shell_present(NULL) || !configured_silent()){
        silent_sample(false,now);return false;
    }
    silent_sample(false,now);
    return lease_force() && lease_take_force();
}
