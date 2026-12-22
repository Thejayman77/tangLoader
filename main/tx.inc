// Sole writer of the FPGA USB TX buffer. Forget partial and non-READ wrappers.
extern unsigned usb53_scans;
unsigned tx55_count,tx55_scans,tx55_bytes;
bool delta55;
static bool valid55;
static uint8_t prev55[31];
static bool fill55(int kind,const uint8_t *p,int n)
{
    bool read=kind==X_OUT && n==31 && !memcmp(p,"USBC",4) && p[15]==0x28;
    bool diff=read && valid55 && delta55;
    valid55=false;
    if(!read)return shell_creg_write(R_TXBUF,p,n);
    unsigned start=usb53_scans;
    for(int i=0;i<n;){
        if(diff && prev55[i]==p[i]){i++;continue;}
        int j=i++;
        while(i<n && (!diff || prev55[i]!=p[i]))i++;
        if(!shell_creg_write(R_TXBUF+j,p+j,i-j))return false;
        tx55_bytes+=i-j;
    }
    tx55_scans+=usb53_scans-start;
    tx55_count++;
    memcpy(prev55,p,31);
    valid55=true;
    return true;
}
