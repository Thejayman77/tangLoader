#include "metadata.h"
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "psa/crypto.h"
#define allocate(n) heap_caps_calloc(1,n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)
static bool digest(const uint8_t *p,size_t n,uint8_t *out){
    size_t size;
    return psa_hash_compute(PSA_ALG_SHA_256,p,n,out,32,&size)==PSA_SUCCESS && size==32;
}
#else
#include <CommonCrypto/CommonDigest.h>
#define allocate(n) calloc(1,n)
static bool digest(const uint8_t *p,size_t n,uint8_t *out){
    return CC_SHA256(p,(CC_LONG)n,out)!=NULL;
}
#endif
/* TLMD0001, CID, capacity and count followed by LBA, payload and
 * SHA-256(LBA || payload). All integers are little endian. */
enum { PAGE=32, LIMIT=8192 };
typedef struct { uint8_t lba[4],data[512],hash[32]; } entry;
struct archive { uint8_t header[32]; unsigned count; entry *pages[LIMIT/PAGE]; };
static uint32_t le(const uint8_t *p){
    return p[0]|p[1]<<8|p[2]<<16|(uint32_t)p[3]<<24;
}
static void put32(uint8_t *p,uint32_t v){for(int i=0;i<4;i++)p[i]=v>>(8*i);}
static entry *at(const archive *a,unsigned i){return a->pages[i/PAGE]+i%PAGE;}
void meta_free(archive *a){
    if(!a)return;
    for(unsigned i=0;i<LIMIT/PAGE;i++)free(a->pages[i]);
    free(a);
}
static bool add(archive *a,uint32_t lba,meta_read fetch){
    unsigned i=a->count;
    if(i>=LIMIT)return false;
    if(i%PAGE==0 && !(a->pages[i/PAGE]=allocate(PAGE*sizeof(entry))))return false;
    entry *e=at(a,i);
    put32(e->lba,lba);
    if(!fetch(lba,e->data) || !digest((const uint8_t *)e,516,e->hash))return false;
    a->count++;
    return true;
}
archive *meta_build(const sd_snapshot *s,meta_read fetch){
#ifdef ESP_PLATFORM
    if(psa_crypto_init()!=PSA_SUCCESS)return NULL;
#endif
    const uint8_t *b=s->boot;
    if(!sd_dos(s) || b[16]!=2 || (b[40]&128))return NULL;
    uint32_t res=b[14]|b[15]<<8, fat=le(b+36), spc=b[13], root=le(b+44);
    uint32_t base_lba=le(b+28);
    uint32_t metadata=res+2*fat,data=base_lba+metadata,n=(le(b+32)-metadata)/spc;
    if(metadata>=LIMIT)return NULL;
    archive *a=allocate(sizeof *a);
    if(!a)return NULL;
    memcpy(a->header,"TLMD0001",8);
    memcpy(a->header+8,s->cid,16);
    put32(a->header+24,s->sectors);
    if(!add(a,0,fetch)||memcmp(at(a,0)->data,s->mbr,512))goto fail;
    for(unsigned i=0;i<metadata;i++){
        if(!add(a,base_lba+i,fetch))goto fail;
        if(!i && memcmp(at(a,1)->data,b,512))goto fail;
        if(i>=res+fat && memcmp(at(a,i+1)->data,at(a,i+1-fat)->data,512))goto fail;
    }
    while(root<0x0ffffff8){
        if(root<2 || root>=n+2 || root>=0x0ffffff0)goto fail;
        uint32_t base=data+(root-2)*spc;
        for(unsigned i=1+metadata;i<a->count;i+=spc)if(le(at(a,i)->lba)==base)goto fail;
        for(unsigned i=0;i<spc;i++)if(!add(a,base+i,fetch))goto fail;
        root=le(at(a,1+res+root/128)->data+4*(root%128))&0x0fffffff;
    }
    put32(a->header+28,a->count);
    return a;
fail:
    meta_free(a);return NULL;
}
size_t meta_size(const archive *a){return a?32+a->count*sizeof(entry):0;}
bool meta_send(const archive *a,meta_sink out,void *ctx){
    if(!a || !out(ctx,a->header,32))return false;
    for(unsigned i=0;i<a->count;i+=PAGE){
        unsigned n=a->count-i;
        if(!out(ctx,at(a,i),(n>PAGE?PAGE:n)*sizeof(entry)))return false;
    }
    return true;
}
bool meta_match(const archive *a,size_t offset,const uint8_t *p,size_t n){
    if(!a || offset>meta_size(a) || n>meta_size(a)-offset)return false;
    while(n){
        size_t index=offset<32?offset:(offset-32)%sizeof(entry);
        size_t m=(offset<32?32:sizeof(entry))-index;
        const uint8_t *data=offset<32?a->header:(const uint8_t *)at(a,(offset-32)/sizeof(entry));
        if(m>n)m=n;
        if(memcmp(data+index,p,m))return false;
        offset+=m;p+=m;n-=m;
    }
    return true;
}
/* Pinned archives only. Never expose arbitrary sector writes over
 * HTTP. Preflight every digest and bind to the captured card before replay. */
bool meta_restore(const archive *a,const sd_snapshot *s,meta_read readback,meta_write write_one){
    if(!a || !write_one || !readback || !sd_dos(s) ||
       memcmp(a->header+8,s->cid,16) || le(a->header+24)!=s->sectors ||
       memcmp(at(a,0)->data,s->mbr,512) || memcmp(at(a,1)->data,s->boot,512))return false;
    uint8_t buf[512];
    for(unsigned i=0;i<a->count;i++){
        entry *e=at(a,i);
        if(!digest((const uint8_t *)e,516,buf)||memcmp(buf,e->hash,32))return false;
    }
    if(!meta_fresh(a,readback))return false;
    const uint8_t *b=s->boot;
    uint32_t base=le(b+28),res=b[14]|b[15]<<8,span=le(b+36);
    uint64_t root=1+res+2ULL*span;
    if(root>=a->count)return false;
    /* At least one entire FAT must still match. Neither a stale root nor
     * two changed allocation maps can be safely repaired from a snapshot. */
    bool matched=false;
    for(unsigned copy=0;copy<2 && !matched;copy++){
        matched=true;
        for(unsigned i=0;i<span;i++){
            uint32_t off=res+copy*span+i;
            if(!readback(base+off,buf))return false;
            if(memcmp(at(a,1+off)->data,buf,512)){matched=false;break;}
        }
    }
    if(!matched)return false;
    /* Never replay LBA zero, the live BPB, FSInfo or root. */
    for(unsigned i=(unsigned)root;i>2;i--){
        entry *e=at(a,i-1);
        uint32_t lba=le(e->lba);
        if(lba!=base+i-2)return false;
        if(lba==base+(b[48]|b[49]<<8))continue;
        if(!readback(lba,buf))return false;
        if(memcmp(buf,e->data,512) && (!write_one(lba,e->data) ||
           !readback(lba,buf) || memcmp(buf,e->data,512)))return false;
    }
    return true;
}

/* Import into a bounded page list. The caller must match its entire digest
 * against a receipt issued by this loader before using the embedded LBAs. */
archive *meta_import(meta_source input,void *ctx,size_t bytes){
    if(bytes<32+2*548 || bytes>32+LIMIT*548 || (bytes-32)%548)return NULL;
    archive *a=allocate(sizeof *a);
    if(!a)return NULL;
    if(!input(ctx,a->header,32) || memcmp(a->header,"TLMD0001",8))goto bad;
    a->count=le(a->header+28);
    if(a->count!=(bytes-32)/548)goto bad;
    for(unsigned i=0;i<a->count;i+=PAGE){
        size_t n=a->count-i;
        a->pages[i/PAGE]=allocate(PAGE*sizeof(entry));
        if(!a->pages[i/PAGE] || !input(ctx,(uint8_t *)at(a,i),(n>PAGE?PAGE:n)*sizeof(entry)))goto bad;
    }
    return a;
bad:
    meta_free(a);return NULL;
}
#ifdef ESP_PLATFORM
static bool hash_chunk(void *ctx,const void *data,size_t n){
    return psa_hash_update(ctx,data,n)==PSA_SUCCESS;
}
bool meta_hash(const archive *a,uint8_t out[32]){
    psa_hash_operation_t op=PSA_HASH_OPERATION_INIT;
    size_t n;
    bool ok=psa_crypto_init()==PSA_SUCCESS && psa_hash_setup(&op,PSA_ALG_SHA_256)==PSA_SUCCESS &&
        meta_send(a,hash_chunk,&op) && psa_hash_finish(&op,out,32,&n)==PSA_SUCCESS && n==32;
    psa_hash_abort(&op);
    return ok;
}
#else
static bool hash_chunk(void *ctx,const void *data,size_t n){
    return CC_SHA256_Update(ctx,data,(CC_LONG)n);
}
bool meta_hash(const archive *a,uint8_t out[32]){
    CC_SHA256_CTX ctx;
    return CC_SHA256_Init(&ctx) && meta_send(a,hash_chunk,&ctx) && CC_SHA256_Final(out,&ctx);
}
#endif

bool meta_fresh(const archive *a,meta_read readback){
    if(!a || a->count<3)return false;
    const uint8_t *boot=at(a,1)->data;
    unsigned fsinfo=boot[48]|boot[49]<<8, res=boot[14]|boot[15]<<8;
    uint64_t root=1+res+2ULL*le(boot+36);
    if(!fsinfo || fsinfo>=res || root>=a->count)return false;
    uint8_t buf[512];
    for(unsigned i=2;i<a->count;i++){
        if(i!=1+fsinfo && i<root)continue;
        entry *e=at(a,i);
        if(!readback(le(e->lba),buf) || memcmp(buf,e->data,512))return false;
    }
    return true;
}
