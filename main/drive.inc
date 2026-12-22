struct write_window {
    uint32_t cookie, first, count, last_sequence;
};
static struct write_window window71;
// Only called from the menu task in an ops session. One dedicated MSC device,
// direct or behind the existing full-speed hub. No raw SCSI passthrough.
#include "esp_random.h"
static struct {
    int owner;
    uint8_t in,out,interface;
    bool it,ot,fault;
    uint32_t blocks,cookie,tag;
} drive={.owner=-1};

static uint32_t be51(const uint8_t *b){
    return (uint32_t)b[0]<<24 | (uint32_t)b[1]<<16 | (uint32_t)b[2]<<8 | b[3];
}
static uint32_t le51(const uint8_t *b){
    return (uint32_t)b[3]<<24 | (uint32_t)b[2]<<16 | (uint32_t)b[1]<<8 | b[0];
}
static void put51(uint8_t *b,uint32_t v){
    b[0]=v;b[1]=v>>8;b[2]=v>>16;b[3]=v>>24;
}
static void drive_remove(int i){
    if(i<0 || i==drive.owner)window71.cookie=0;
    if(i<0 || i==drive.owner)drive=(typeof(drive)){.owner=-1};
}
static bool drive_config(int i,const uint8_t *d,int n){
    if(drive.owner>=0 || s.speed!=USB_SPEED_FULL || n<9 || d[0]!=9 || d[1]!=2 ||
       d[4]!=1 || (d[2]+256*d[3])!=n)return false;
    int in=0,out=0,iface=0,number=0;
    for(int o=9;o<n;){
        if(n-o<2 || d[o]<2 || d[o]>n-o)return false;
        const uint8_t *p=d+o;
        if(p[1]==4){
            if(p[0]<9 || iface++ || p[3] || p[4]!=2 || p[5]!=8 || p[6]!=6 || p[7]!=0x50)return false;
            number=p[2];
        }else if(p[1]==5){
            if(!iface || p[0]<7 || p[3]!=2 || p[4]!=64 || p[5] ||
               (p[2]&0x70) || !(p[2]&15))return false;
            int *ep=p[2]&128?&in:&out;
            if(*ep)return false;
            *ep=p[2]&15;
        }
        o+=d[o];
    }
    if(!in || !out)return false;
    drive_remove(-1);
    drive.interface=number;drive.owner=i;drive.in=in;drive.out=out;
    return true;
}
static bool drive_in(uint8_t *dst,int length){
    status56=length==13;
    stage56=status56?"status":"data";
    tries57=0;
    for(int skip=0;skip<4;skip++){
        uint8_t b[64];int pid=0;
        int n=bulk_in53(drive.it,drive.in,b,&pid);
        if(n<0)return false;
        why57="PID";
        if(pid!=0xc3 && pid!=0x4b)return false;
        if((pid==0x4b)!=drive.it)continue; // duplicate after a lost handshake
        why57="length";
        if(n!=length)return false;
        why57="payload";
        memcpy(dst,b,n);drive.it=!drive.it;
        return true;
    }
    return false;
}
// BOT: OUT always consists solely of a fixed 31-byte command wrapper.
static int command54(uint8_t op,uint32_t sector,uint8_t *data,unsigned blocks){
    uint8_t b[31]={'U','S','B','C'},cs[13];
    int len;
    switch(op){
    case 0x12:len=36;break; // INQUIRY
    case 0:len=0;break; // TEST UNIT READY
    case 3:len=18;break; // REQUEST SENSE
    case 0x25:len=8;break; // READ CAPACITY (10)
    case 0x28:
        if(!drive.cookie || !blocks || blocks>2 || sector>=drive.blocks ||
           blocks>drive.blocks-sector)return -1;
        len=512*blocks;
        b[17]=sector>>24;b[18]=sector>>16;b[19]=sector>>8;b[20]=sector;b[23]=blocks;
        break;
    default:return -1;
    }
    put51(b+4,++drive.tag);put51(b+8,len);
    b[12]=len?0x80:0;b[14]=op>=0x20?10:6;b[15]=op;
    if(op<0x20)b[19]=len;
    pos57=code57=pid57=len57=tries57=0;
    tog57=drive.ot;
    why57="OUT";
    op56=op;
    stage56="wrapper";
    if(xact(X_OUT,drive.ot,drive.out,b,31,NULL,NULL,80)!=RC_OK)return -1;
    drive.ot=!drive.ot;in_configured=false;
    for(int k=0;k<len;k+=64)
        {
            pos57=k;
            if(!drive_in(data+k,len-k>=64?64:len-k))return -1;
        }
    pos57=len;
    if(!drive_in(cs,13) || memcmp(cs,"USBS",4) || le51(cs+4)!=drive.tag ||
       le51(cs+8) || cs[12]>1)return -1;
    return cs[12];
}
static int drive_command(uint8_t op,uint32_t sector,uint8_t *data){
    return command54(op,sector,data,1);
}
// Match DOSPGA's per-client GET_MAX_LUN. LUN 0 only. A device with a
// single LUN may STALL the data phase. Never issue a class reset here.
// Using the packet interface preserves STALL vs timeout and the exact
// received length (control() merges failures and clips extra bytes).
static bool drive_lun0(void){
    uint8_t setup[8]={0xa1,0xfe,0,0,drive.interface,0,1,0};
    uint8_t data[64];
    int n=0;
    stage56="max-lun";
    in_configured=false;
    why57="setup";
    if(xact(X_SETUP,0,0,setup,8,NULL,NULL,100)!=RC_OK)return false;
    why57="data";
    int rc=xact(X_IN,1,0,NULL,0,data,&n,100);
    if(rc==RC_STALL)return true;
    if(rc!=RC_OK || n!=1 || data[0]>15)return false;
    why57="status";
    return xact(X_OUT,1,0,NULL,0,NULL,NULL,100)==RC_OK;
}
static bool drive_probe(void){
    uint8_t b[36];
    drive.cookie=0;drive.blocks=0;
    if(drive_command(0x12,0,b))return false;
    stage56="inquiry";
    if((b[0]&0x1f)!=0)return false;
    for(int retry=0;retry<4;retry++){
        int ready=drive_command(0,0,NULL);
        if(ready<0)return false;
        if(!ready){
            if(drive_command(0x25,0,b))return false;
            stage56="capacity";
            if(be51(b+4)!=512 || be51(b)==UINT32_MAX)return false;
            drive.blocks=be51(b)+1;
            drive.cookie=esp_random();
            return drive.cookie!=0;
        }
        if(drive_command(3,0,b))return false;
    }
    return false;
}
static uint32_t drive_crc(const uint8_t *p,int n){
    uint32_t crc=~0U;
    for(int i=0;i<n;i++){
        if(i>=20 && i<24)continue;
        crc^=p[i];
        for(int j=0;j<8;j++)crc=(crc>>1)^((crc&1)?0xedb88320U:0);
    }
    return ~crc;
}
static bool send70(const uint8_t *p,int n){
    if(xact(X_OUT,drive.ot,drive.out,p,n,NULL,NULL,80)!=RC_OK)return false;
    drive.ot=!drive.ot;
    in_configured=false;
    return true;
}
static bool status70(void){
    uint8_t cs[13];
    return drive_in(cs,13) && !memcmp(cs,"USBS",4) &&
        le51(cs+4)==drive.tag && !le51(cs+8) && !cs[12];
}
// NULL payload means SYNCHRONIZE CACHE(10), IMMED=0.
static bool out70(uint32_t sector,const uint8_t *data){
    uint8_t b[31]={'U','S','B','C'};
    put51(b+4,++drive.tag);
    b[14]=10;
    b[15]=op56=data?0x2a:0x35;
    if(data){
        put51(b+8,512);
        b[17]=sector>>24;b[18]=sector>>16;b[19]=sector>>8;b[20]=sector;
        b[23]=1;
    }
    stage56="wrapper";
    if(!send70(b,31))return false;
    if(data){
        stage56="out-data";
        for(pos57=0;pos57<512;pos57+=64)
            if(!send70(data+pos57,64))return false;
    }
    return status70();
}
// One write, synchronous flush, independent readback. Never replay a
// failed operation. The sequence must advance even after response loss.
static bool write70(struct write_window *w,const uint8_t *p,int n,uint32_t lba){
    if(n!=536 || memcmp(p,"US51",4) || p[4]!=4 || p[5] || p[6] || p[7] ||
       drive_crc(p,n)!=le51(p+20))return false;
    int owner=drive.owner;
    uint32_t seq=le51(p+8);
    if(owner<0 || drive.fault || !s_dev[owner].used || s_dev[owner].reseat ||
       !w->cookie || w->cookie!=drive.cookie || le51(p+12)!=w->cookie ||
       !w->first || w->first>=drive.blocks || w->count>drive.blocks-w->first ||
       lba<w->first || lba-w->first>=w->count || seq<=w->last_sequence)return false;
    w->last_sequence=seq;
    uint8_t old=s_cur_addr,check[512];
    s_cur_addr=s_dev[owner].addr;
    begin56();
    bool ok=out70(lba,p+24) && out70(0,NULL) &&
        !drive_command(0x28,lba,check) && !memcmp(check,p+24,512);
    if(!ok){
        drive.fault=true;
        w->cookie=0;
        if(s_dev[owner].port)s_dev[owner].reseat=true;
    }
    finish56(!ok);
    s_cur_addr=old;
    return ok;
}
// Only an explicit scan-rw can create a window. All later LBAs are relative.
static bool signature71(const uint8_t *p){return p[510]==85 && p[511]==170;}
static bool partition71(const uint8_t *m,uint32_t capacity,uint32_t *base,uint32_t *count){
    const uint8_t *e=m+446;
    if(!signature71(m) || (e[0]&127) || (e[4]!=11 && e[4]!=12))return false;
    for(int i=16;i<64;i++)if(e[i])return false; // single primary only
    *base=le51(e+8);*count=le51(e+12);
    return *base && *base<capacity && *count && *count<=capacity-*base;
}
static bool volume71(const uint8_t *p,uint32_t base,uint32_t count){
    uint32_t reserved=p[14]+256*p[15],sz=le51(p+36),n=le51(p+32),spc=p[13];
    if(!signature71(p) || p[11] || p[12]!=2 || !spc || spc>128 || (spc&(spc-1)) ||
       !reserved || p[16]!=2 || p[17] || p[18] || p[19] || p[20] || p[22] || p[23] ||
       le51(p+28)!=base || !n || n>count || reserved>=n || !sz || sz>(n-reserved)/2 ||
       le51(p+40))return false;
    uint32_t clusters=(n-reserved-2*sz)/spc;
    return clusters>=65525 && clusters<0xffffff0 && sz*128ULL>=clusters+2 &&
           le51(p+44)>=2 && le51(p+44)<clusters+2;
}
// One primary Microsoft Basic Data entry, no hybrid or additional volumes.
// GPT fields are 64-bit. Require the upper halves to be zero before use.
static bool zero74(const uint8_t *p,unsigned n){
    while(n--)if(*p++)return false;
    return true;
}
static uint32_t crc74(uint32_t c,const uint8_t *p,unsigned n){
    while(n--){
        c^=*p++;
        for(unsigned j=0;j<8;j++)c=(c>>1)^((c&1)?0xedb88320U:0);
    }
    return c;
}
static bool lba74(const uint8_t *p,uint32_t expected){
    return le51(p)==expected && !le51(p+4);
}
static bool header74(uint8_t *p,uint32_t cap,bool backup){
    uint32_t crc=le51(p+16);
    put51(p+16,0);
    return !memcmp(p,"EFI PART",8) && le51(p+8)==0x10000 && le51(p+12)==92 &&
        !le51(p+20) && ~crc74(~0U,p,92)==crc && !zero74(p+56,16) &&
        lba74(p+24,backup?cap-1:1) && lba74(p+32,backup?1:cap-1) &&
        !le51(p+44) && !le51(p+52) && le51(p+40)>=34 && le51(p+48)<=cap-34 &&
        lba74(p+72,backup?cap-33:2) && le51(p+80)==128 && le51(p+84)==128;
}
// p has room for a paired read (the 1,024-byte data area of the reply).
// Return -1 for transport error, 0 for unsupported layout, 1 for a match.
static int gpt74(uint8_t *p,uint32_t cap,uint32_t *base,uint32_t *count){
    static const uint8_t basic[16]={0xa2,0xa0,0xd0,0xeb,0xe5,0xb9,0x33,0x44,
                                    0x87,0xc0,0x68,0xb6,0xb7,0x26,0x99,0xc7};
    const uint8_t *e=p+446;
    if(cap<68 || !signature71(p) || e[0] || e[4]!=0xee || le51(e+8)!=1 ||
       (le51(e+12)!=cap-1 && le51(e+12)!=UINT32_MAX) || !zero74(e+16,48))return 0;
    uint8_t h[92],entry[128];
    uint32_t lo=0,hi=0;
    for(int copy=0;copy<2;copy++){
        if(drive_command(0x28,copy?cap-1:1,p))return -1;
        if(!header74(p,cap,copy!=0))return 0;
        if(!copy)memcpy(h,p,sizeof h);
        else if(memcmp(h+40,p+40,32) || le51(p+88)!=le51(h+88))return 0;
        uint32_t table=le51(p+72),crc=~0U;
        for(unsigned i=0;i<32;i+=2){
            if(esp_timer_get_time()-start56>=budget74)return -1;
            if(command54(0x28,table+i,p,2))return -1;
            crc=crc74(crc,p,1024);
            if(!i){
                if(!copy){
                    if(memcmp(p,basic,16) || zero74(p+16,16) ||
                       le51(p+36) || le51(p+44) || !zero74(p+48,8))return 0;
                    lo=le51(p+32);hi=le51(p+40);
                    if(lo<le51(h+40) || hi>le51(h+48) || hi<lo)return 0;
                    memcpy(entry,p,sizeof entry);
                }else if(memcmp(entry,p,sizeof entry))return 0;
            }
            unsigned skip=i?0:128;
            if(!zero74(p+skip,1024-skip))return 0;
        }
        if(~crc!=le51(h+88))return 0;
    }
    *base=lo;*count=hi-lo+1;
    return 1;
}
static bool grant71(uint8_t *scratch){
    uint32_t start,count;
    if(shell_creg_r8(0x10)!=0x71)return false;
    if(drive_command(0x28,0,scratch))goto fail;
    if(!partition71(scratch,drive.blocks,&start,&count)){
        budget74=3200000; // two complete GPT copies within the guest 4 s wait
        int result=gpt74(scratch,drive.blocks,&start,&count);
        if(result<0)goto fail;
        if(!result)return false;
    }
    if(drive_command(0x28,start,scratch))goto fail;
    if(!volume71(scratch,start,count))return false;
    // Require working synchronous cache flush before the first write.
    if(!out70(0,NULL))goto fail;
    if(esp_timer_get_time()-start56>=budget74)goto fail;
    window71=(struct write_window){drive.cookie,start,le51(scratch+32),0};
    return true;
fail:
    drive.fault=true;
    return false;
}
static int dispatch71(const uint8_t *req,int len,uint8_t *out){
    if((len!=24 && len!=536) || memcmp(req,"US51",4) ||
       drive_crc(req,len)!=le51(req+20) || req[5] || req[7] || req[6]>3 ||
       (!le51(req+8) && req[4]>=4) || req[4]<1 || req[4]>5 ||
       (req[4]==4)!=(len==536) || (req[4]!=2 && req[4]!=3 && req[6]))return 0;
    unsigned op=req[4];
    memcpy(out,req,24);out[5]=1;
    int owner=drive.owner;
    uint8_t saved=s_cur_addr;
    int reply=24;
    if(owner>=0 && !drive.fault && s_dev[owner].used && !s_dev[owner].reseat){
        uint32_t lba=le51(req+16);
        bool rw=window71.cookie && window71.cookie==drive.cookie;
        if(op==4){
            if(rw && lba<window71.count &&
               write70(&window71,req,len,window71.first+lba))out[5]=0;
        }else{
            s_cur_addr=s_dev[owner].addr;
            begin56();
            if(op==1 || op==5){
                window71.cookie=0;
                if(drive_lun0() && drive_probe()){
                    if(op==1 || grant71(out+24)){
                        put51(out+12,drive.cookie);
                        put51(out+16,op==1?drive.blocks:window71.count);
                        out[5]=0;
                    }
                }else drive.fault=true;
            }else if(drive.cookie && le51(req+12)==drive.cookie){
                unsigned blocks=op-1,limit=rw?window71.count:drive.blocks;
                if(lba<limit && blocks<=limit-lba){
                    if(!command54(0x28,lba+(rw?window71.first:0),out+24,blocks)){
                        out[5]=0;reply+=512*blocks;
                    }else drive.fault=true;
                }
            }
            finish56(drive.fault);
            if(drive.fault && s_dev[owner].port)s_dev[owner].reseat=true;
        }
    }
    s_cur_addr=saved;
    put51(out+20,drive_crc(out,reply));
    return reply;
}
int usb_drive_request(const uint8_t *req,int len,uint8_t *out){
    verify71=len>=5 && (req[4]==4 || req[4]==5);
    int r=dispatch71(req,len,out);
    verify71=false;
    return r;
}
