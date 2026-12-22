#pragma once
#include "linux_setup.h"
#include "portable.h"

// Sidecar per physical card so changing cards cannot orphan an interrupted
// installation. Reuse the atomic, CRC-protected 32-byte identity payload.
static inline void location_key(uint8_t key[32],const struct extent *e)
{
    memcpy(key,e->cid,16);
    memcpy(key+16,"TLslot03",8);
    for(int i=0;i<4;i++){
        key[24+i]=e->base>>(8*i);
        key[28+i]=e->count>>(8*i);
    }
}
static inline bool location_ok(const struct extent *e,bool publish,bool required)
{
    if(!portable_extent(e->base,e->count))return false;
    char file[sizeof LINUX_ID_PATH+36]=LINUX_ID_PATH ".p";
    uint8_t key[32];
    location_key(key,e);
    for(int i=0;i<16;i++)snprintf(file+sizeof LINUX_ID_PATH+1+2*i,3,"%02x",e->cid[i]);
    if(!setup_absent(file))return linux_id_equal(file,key);
    if(required)return false;
    return !publish || linux_store_identity(file,key);
}
static inline bool location_approved(const struct extent *e,const uint8_t approved[32])
{
    uint8_t key[32];
    location_key(key,e);
    return !memcmp(key,approved,32);
}
