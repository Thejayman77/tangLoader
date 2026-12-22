// Called under the launch lock after mounting and validating the card.
// An existing Linux folder is authoritative even when incomplete.
// Never use an older installer or fall back on an I/O error.
static FRESULT linux_bundle_path(bool install, bool checking, const char **path)
{
    if (install) {
        *path = TL_INSTALL;
        return FR_OK;
    }
    FILINFO info;
    FRESULT r = f_stat("0:/ROMS/LINUX", &info);
    if (r == FR_NO_FILE || r == FR_NO_PATH) {
        *path = checking ? "0:/ROMS/ARCADE/CHECK.TLX" : "0:/ROMS/ARCADE/TLU77.TLX";
        return FR_OK;
    }
    if (r != FR_OK) return r;
    if (!(info.fattrib & AM_DIR)) return FR_INVALID_OBJECT;
    *path = checking ? TL_CHECK : TL_NORMAL;
    return FR_OK;
}
