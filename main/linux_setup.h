#pragma once
#include "linux_provision.h"

// Old installers could open a shell before identity publication.
// Only records from the reboot-only installer qualify for erase retry.
#define TL_LEGACY LINUX_ID_PATH ".setup"
#define TL_PENDING LINUX_ID_PATH ".setup64"
#define TL_INSTALL "0:/ROMS/LINUX/INSTALL.TLX"
#define TL_NORMAL  "0:/ROMS/LINUX/TLU77.TLX"
#define TL_CHECK   "0:/ROMS/LINUX/CHECK.TLX"

// The installer writes a packaged ext4 volume, with block zero last.
// Its UUID is shared by copies. The controller also binds the physical CID.
static const uint8_t setup_uuid[16] = {30,125,140,108,251,85,66,9,155,21,230,131,178,90,202,122};
static inline bool setup_absent(const char *path)
{
    int fd=open(path,O_RDONLY);
    if(fd<0) return errno==ENOENT;
    close(fd);
    return false;
}
static inline bool setup_new(void)
{
    return setup_absent(LINUX_ID_PATH) && setup_absent(TL_LEGACY) && setup_absent(TL_PENDING);
}
static inline bool setup_blank(const uint8_t *sector)
{
    if(sector[0]!=0 && sector[0]!=255) return false;
    for(int i=1;i<512;i++) if(sector[i]!=sector[0]) return false;
    return true;
}
static inline bool setup_volume(const uint8_t sb[1024])
{
    if(sb[56]!=0x53 || sb[57]!=0xef || memcmp(sb+104,setup_uuid,16) ||
       memcmp(sb+120,"TLROOT",7) || memcmp(sb+4,"\0\0\100\0",4) ||
       memcmp(sb+336,"\0\0\0\0",4) || memcmp(sb+24,"\2\0\0\0",4)) return false;
    // ext4 metadata_csum uses CRC32C without the final inversion.
    uint32_t crc=UINT32_MAX;
    for(unsigned i=0;i<1020;i++){
        crc^=sb[i];
        for(unsigned j=0;j<8;j++)crc=(crc>>1)^((crc&1)?0x82f63b78u:0);
    }
    for(unsigned i=0;i<4;i++)if(sb[1020+i]!=(uint8_t)(crc>>(8*i)))return false;
    return true;
}
static inline bool setup_pending(uint8_t cid[16])
{
    uint8_t uuid[16];
    return setup_absent(LINUX_ID_PATH) && setup_absent(TL_LEGACY) &&
           linux_read_identity(TL_PENDING,cid,uuid) && !memcmp(uuid,setup_uuid,16);
}
static inline bool setup_stage(const uint8_t cid[16])
{
    uint8_t pins[32];
    memcpy(pins,cid,16);
    memcpy(pins+16,setup_uuid,16);
    if(setup_new()) return linux_store_identity(TL_PENDING,pins);
    uint8_t old[16];
    if(!setup_pending(old))return false;
    if(!memcmp(old,cid,16))return true;
    // Keep the old record intact until its replacement has been verified.
    const char *next=TL_PENDING ".next";
    if(unlink(next) && errno!=ENOENT)return false;
    return linux_store_identity(next,pins) && !rename(next,TL_PENDING) &&
           linux_id_equal(TL_PENDING,pins);
}
// Only during a verified normal/check launch under the ops lock. A pending
// record alone never grants access or triggers another installation.
static inline bool setup_match(const uint8_t cid[16],const uint8_t sb[1024],bool publish)
{
    uint8_t saved[16],uuid[16];
    if(sb[56]!=0x53 || sb[57]!=0xef) return false;
    if(!setup_absent(LINUX_ID_PATH))
        return setup_absent(TL_PENDING) && linux_identity(saved,uuid) &&
            !memcmp(cid,saved,16) && !memcmp(sb+104,uuid,16);
    const char *pending=setup_absent(TL_LEGACY)?TL_PENDING:TL_LEGACY;
    if(!linux_read_identity(pending,saved,uuid) || memcmp(cid,saved,16) ||
       memcmp(uuid,setup_uuid,16) || !setup_volume(sb)) return false;
    if(!publish) return true;
    return !rename(pending,LINUX_ID_PATH) && linux_identity(saved,uuid) &&
        !memcmp(cid,saved,16) && !memcmp(uuid,setup_uuid,16);
}
