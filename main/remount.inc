/* Existing card operations register diskio on demand and unmount on return.
 * Refresh the DOS view inside the writer's exclusive session. */
bool card_partition_remount(const sd_info_t *info,uint32_t base)
{
    static FATFS dos;
    ensure_disk_registered();
    s_ready=false;
    s_writable=false;
    if(f_mount(NULL,"0:",0)!=FR_OK || f_mount(NULL,"1:",0)!=FR_OK) return false;
    s_sd=*info;
    s_ready=true;
    bool ok=f_mount(&dos,"0:",1)==FR_OK && dos.volbase==base && dos.fs_type==FS_FAT32;
    if(f_mount(NULL,"0:",0)!=FR_OK) ok=false;
    s_ready=false;
    return ok;
}
