// The controller must already know this exact installation and its bounds.
// Never treat a pending install, an arbitrary ext4 volume or a moved partition
// as permission to erase. A deliberately blank header is also recoverable.
static bool reinstall_allowed(const struct extent *e)
{
    static uint8_t sb[1024];
    uint8_t cid[16],uuid[16];
    return !lease_dirty() && !journal_pending() &&
           setup_absent(TL_LEGACY) && setup_absent(TL_PENDING) &&
           linux_identity(cid,uuid) && !memcmp(cid,e->cid,16) &&
           !memcmp(uuid,setup_uuid,16) && location_ok(e,false,true) &&
           (blank_header(e) ||
            (sd_native_read(e->base+2,sb) && sd_native_read(e->base+3,sb+512) &&
             setup_volume(sb)));
}

static bool reinstall_begin(const struct extent *e)
{
    uint8_t cid[16];
    if (!reinstall_allowed(e) || !native_confirm(e)) return false;
    // Commit recovery first. If power fails before invalidation, Continue
    // sees the still-valid volume and boots it. Afterwards it needs new consent.
    if (rename(LINUX_ID_PATH,TL_PENDING) || !setup_pending(cid) ||
        memcmp(cid,e->cid,16)) return false;
    return blank_header(e) || sd_clear_linux_superblock(e->base,e->count,e->cid);
}
