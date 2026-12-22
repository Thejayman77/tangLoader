/* Unit 1. Menu task owns shell transfers inside the existing poll session.
 * Packet queues have a single producer and consumer. Only the TCP/IP thread
 * mutates lwIP interfaces. It never calls ops, shell, or storage functions. */
#include <string.h>
#include <stdatomic.h>
#include "esp_timer.h"
#include "esp_random.h"
#include <time.h>
#include "lwip/netif.h"
#include "lwip/tcpip.h"
#include "lwip/ip4.h"
#include "lwip/lwip_napt.h"
#include "lwip/dns.h"
#include "shell.h"
#include "tl_bridge.h"
#include "usb.h"

#define PEER PP_HTONL(0x0a4d2e02UL)
#define HOST PP_HTONL(0x0a4d2e01UL)
#define DEPTH 4
typedef struct { uint16_t n; uint8_t data[1500]; } frame_t;
static frame_t rx[DEPTH], tx, usb_local;
static atomic_uint first,last;
static struct netif nic;
static bool up;
static int64_t probe_after;

static err_t deliver(struct netif *dev, struct pbuf *p, const ip4_addr_t *dst)
{
    unsigned i=last;
    if (dst->addr!=PEER || p->tot_len<20 || p->tot_len>1500) return ERR_RTE;
    if (i-first>=DEPTH) return ERR_MEM;
    frame_t *f=&rx[i%DEPTH];
    f->n=p->tot_len;
    if (pbuf_copy_partial(p,f->data,f->n,0)!=f->n) return ERR_BUF;
    // Controller-local replies have a private path. Never accept a
    // network packet claiming the bridge address, including fragments.
    if (!memcmp(f->data+12,"\x0a\x4d\x2e\x01",4)) return ERR_RTE;
    last=i+1;
    return ERR_OK;
}

static err_t setup(struct netif *n)
{
    n->name[0]='t'; n->name[1]='l';
    n->mtu=1500;
    n->output=deliver;
    return ERR_OK;
}

static void attach(void *arg)
{
    ip4_addr_t ip={HOST}, mask={PP_HTONL(0xfffffffcUL)}, gw={0};
    struct netif *sta=netif_default;
    if (!sta || !netif_is_up(sta) || !netif_is_link_up(sta) ||
        ip4_addr_isany_val(*netif_ip4_addr(sta)) ||
        ip4_addr_netcmp(&ip,netif_ip4_addr(sta),netif_ip4_netmask(sta))) return;
    if (!netif_add(&nic,&ip,&mask,&gw,NULL,setup,tcpip_input)) return;
    netif_set_link_up(&nic);
    netif_set_up(&nic);
    if (!ip_napt_enable_netif(&nic,1)) {
        netif_remove(&nic);
        return;
    }
    up=true;
}

static void detach(void *arg)
{
    ip_napt_enable_netif(&nic,0);
    netif_remove(&nic);
    first=last=0;
    up=false;
}

void tl_bridge_stop(void)
{
    if (up) tcpip_callback_wait(detach,NULL);
    probe_after=0;
    usb_local.n=0;
}

// Guest-only DNS discovery. Reply directly to the exact TL46 datagram,
// without opening any port on the controller. Swapping IPv4 addresses
// preserves the header checksum. UDP checksum zero is legal on IPv4.
static void discovery(void)
{
    const ip_addr_t *dns=dns_getserver(0);
    unsigned i=last;
    if (i-first>=DEPTH) return;
    frame_t *f=&rx[i%DEPTH];
    f->n=tx.n;
    uint8_t *b=f->data;
    memcpy(b,tx.data,tx.n);
    memcpy(b+12,tx.data+16,4); memcpy(b+16,tx.data+12,4);
    memcpy(b+20,tx.data+22,2); memcpy(b+22,tx.data+20,2);
    b[26]=b[27]=0;
    uint8_t *answer=b+28;
    if (tx.n==72) {
        memcpy(answer,"OK47",4);
        answer+=4;
        time_t now=time(NULL);
        uint32_t seconds=lwip_htonl(now>=1767225600 && now<=UINT32_MAX ? (uint32_t)now : 0);
        memcpy(answer+4,&seconds,4);
        esp_fill_random(answer+8,32);
    }
    memset(answer,0,4);
    if (IP_IS_V4(dns)) memcpy(answer,&ip_2_ip4(dns)->addr,4);
    last=i+1;
}

static void submit(void *arg)
{
    const uint8_t *b=tx.data;
    int n=tx.n;
    struct netif *sta=netif_default;
    if (!sta || sta==&nic || !netif_is_link_up(sta) || !netif_is_up(sta) ||
        ip4_addr_isany_val(*netif_ip4_addr(sta)) ||
        ip4_addr_netcmp(netif_ip4_addr(&nic),netif_ip4_addr(sta),netif_ip4_netmask(sta))) return;
    if (n<28 || n>1500 || b[0]!=0x45 || (b[2]*256+b[3])!=n ||
        (b[6]&0x3f) || b[7] || memcmp(b+12,"\x0a\x4d\x2e\x02",4)) return;
    if (b[9]==17) {
        if (b[24]*256+b[25]!=n-20) return;
    } else if (b[9]==6) {
        if (n<40 || b[32]>>4<5 || (b[32]>>4)*4>n-20) return;
    } else if (b[9]!=1 || b[20]!=8) return;
    if (b[16]==0 || b[16]==127 || b[16]>=224 ||
        !memcmp(b+16,&netif_ip4_addr(sta)->addr,4)) return;
    if (!memcmp(b+16,"\x0a\x4d\x2e",3) && b[19]<4) {
        if (b[19]==1 && b[9]==17 && b[22]*256+b[23]==4046 &&
            ((n==32 && !memcmp(b+28,"TL46",4)) ||
             (n==72 && !memcmp(b+28,"TL47",4)))) discovery();
        return;
    }
    struct pbuf *p=pbuf_alloc(PBUF_LINK,n,PBUF_RAM);
    if (!p) return;
    if (pbuf_take(p,b,n)!=ERR_OK || ip4_input(p,&nic)!=ERR_OK) pbuf_free(p);
}

extern void usb54_scan(bool);
extern unsigned usb53_scans,usb53_naks;
extern bool delta55;
bool fast55;
unsigned usb53[7]; // replies, BOT us, publish us, inter-request us, scans, NAKs, deferred
static int64_t last53,done53;
static bool timing53;
// Menu task is the sole writer. The existing gated /api/usb reader only
// runs after Linux releases the card. Retain the longest consecutive read.
// Exclude the gap before the first sector and any subsequent gap >150 ms.
unsigned read69_stats[6]; // sectors, total us, USB us, publish us, gap us, mode
static void read69_sample(const uint8_t *p,int64_t start,int64_t done,int64_t posted){
    static uint32_t disk,next;
    static int64_t last;
    static unsigned current[6];
    uint32_t key,lba;
    memcpy(&key,p+12,4);memcpy(&lba,p+16,4);
    if(!key || (p[4]!=2 && p[4]!=3))return;
    if(!last || disk!=key || lba!=next || p[6]!=current[5] ||
       start-last>150000 || current[1]>3000000000u){
        memset(current,0,sizeof current);
        current[5]=p[6];
        last=start;
    }
    current[0]+=p[4]-1;
    current[1]+=(unsigned)(posted-last);
    current[2]+=(unsigned)(done-start);
    current[3]+=(unsigned)(posted-done);
    current[4]+=(unsigned)(start-last);
    if(current[0]>=read69_stats[0])memcpy(read69_stats,current,sizeof current);
    next=lba+p[4]-1;disk=key;last=posted;
}
static int64_t started69;

static void published53(int sent)
{
    if (timing53 && sent==1) {
        fast55=usb_local.data[6]!=0;
        last53=esp_timer_get_time();
        read69_sample(usb_local.data,started69,done53,last53);
        usb53[0]+=usb_local.n==1048 ? 2 : 1;
        usb53[2]+=(unsigned)(last53-done53);
    } else last53=0;
    timing53=false;
}
static int publish54(const frame_t *f)
{
        for (int j=0;j<f->n;j+=512) {
            int n=f->n-j;
            bool quick=f==&usb_local && timing53 && f->data[6]>=2 && f->data[6]<=3;
            if (!(quick?shell_stream_usb55:shell_stream_to_core)(0x700000+j,f->data+j,n>512?512:n)) return -1;
        }
        uint8_t publish=0;
        return shell_stream_to_core(0x700800+f->n,&publish,1);
}

static int publish52(const frame_t *f){
    usb54_scan(f==&usb_local);
    int sent=publish54(f);
    usb54_scan(false);
    return sent;
}
// Static IDs only. Every card launch clears the previous selection.
static _Atomic(const char *) launch_id = "";
// The menu task owns the return request. A new card launch invalidates it.
static atomic_bool armed;
static bool finished;
static uint8_t ticket[8], source_port[2];
void tl_launch_set(const char *id) { armed=false; launch_id=id; }
bool tl_launch_finished(void)
{
    bool done=finished;
    finished=false;
    return done;
}

// Exact guest-only UDP query on the private link. No Wi-Fi dependency.
// Echo the request nonce and swap endpoints as in TL47 discovery.
static bool launch_packet(const uint8_t *b, int n)
{
    if (n != 52 || b[0]!=0x45 || b[2] || b[3]!=52 || (b[6]&0x3f) || b[7] ||
        b[9]!=17 || memcmp(b+12,"\x0a\x4d\x2e\x02\x0a\x4d\x2e\x01",8) ||
        memcmp(b+22,"\x0f\xce\x00\x20",4) ) return false;
    return true;
}

static bool launch_return(const uint8_t *b, int n)
{
    if (!launch_packet(b,n) || memcmp(b+28,"BY81",4) || !armed ||
        memcmp(b+20,source_port,2) || memcmp(b+44,ticket,8)) return false;
    armed=false;
    finished=true;
    return true;
}

static bool launch_query(uint8_t *b, int n)
{
    if (!launch_packet(b,n) || memcmp(b+28,"TL80",4)) return false;
    bool wants_return = !memcmp(b+36,"RT81",4);

    b[15]=1; b[19]=2;
    memcpy(b+22,b+20,2); b[20]=15; b[21]=206;
    b[26]=b[27]=0;
    memcpy(b+28,"OK80",4);
    memset(b+36,0,16);
    const char *id=launch_id;
    memcpy(b+36,id,strnlen(id,15));
    if (*id && wants_return && strlen(id)<8) {
        memcpy(source_port,b+22,2);
        esp_fill_random(ticket,sizeof ticket);
        ticket[0]|=1;
        memcpy(b+44,ticket,sizeof ticket);
    }
    return true;
}

bool tl_bridge_poll(bool local)
{
    fast55=false;
    int64_t now=esp_timer_get_time();
    // Local USB packets require no Wi-Fi interface.
    int full=shell_creg_r8(0x7802);
    if (full<0) {probe_after=now+250000;return false;}
    if (!local && !up && now>=probe_after && (tcpip_callback_wait(attach,NULL)!=ERR_OK || !up))
        probe_after=now+1000000;
    // One frame per direction per poll. Never retry a commit or pop
    // after transport failure. TCP can recover a lost datagram.
    unsigned i=first;
    if (!full && (usb_local.n || (!local && up && i!=last))) {
        const frame_t *f=usb_local.n?&usb_local:&rx[i%DEPTH];
        int sent=publish52(f); if(sent<0) return false;
        full=1;
        if (f==&usb_local) {published53(sent);usb_local.n=0;} else first=i+1;
        if (!sent) return false;
    }
    int h=shell_creg_r8(0x7801),l=shell_creg_r8(0x7800);
    if (h<0 || l<0 || h!=shell_creg_r8(0x7801)) return false;
    int n=h*256+l;
    if(!n && last53 && now-last53<12000 && usb_local.data[6]==3)fast55=true;
    if (n>=20 && n<=1500) {
        tx.n=n;
        if (!shell_creg_block_read(0x7000,tx.data,n) || !shell_creg_w8(0x7802,1)) return false;
        if (!memcmp(tx.data,"US51",4)) {
            if (!usb_local.n && (!local || (tx.data[4]>=2 && tx.data[4]<=4))) {
                int64_t start=started69=esp_timer_get_time();
                unsigned scans=usb53_scans,naks=usb53_naks;
                usb54_scan(true);
                delta55=tx.data[6]==3;
                usb_local.n=usb_drive_request(tx.data,n,usb_local.data);
                delta55=false;
                usb54_scan(false);
                done53=esp_timer_get_time();
                timing53=usb_local.n==536 || usb_local.n==1048;
                if (timing53) {
                    usb53[1]+=(unsigned)(done53-start);
                    if (last53) usb53[3]+=(unsigned)(start-last53);
                    usb53[4]+=usb53_scans-scans;
                    usb53[5]+=usb53_naks-naks;
                    if (full)usb53[6]++;
                }
                last53=0;
            }
            if (!full && usb_local.n) {
                int sent=publish52(&usb_local);published53(sent);
                usb_local.n=0;
                if (sent!=1) return false;
            }
        } else if (!local && launch_return(tx.data,n)) {
            return true;
        } else if (!local && !full && launch_query(tx.data,n)) {
            if (publish52(&tx)!=1) return false;
            if (tx.data[36]) armed=tx.data[44]!=0;
            launch_id="";
        } else if(!local && up) tcpip_callback_wait(submit,NULL);
    }
    return true;
}
