/* sd.c private SPI primitives, called only in the trial ops session. */
static bool extent_read_register(uint8_t command, uint8_t data[18])
{
    if (sd_cmd(command,0,0xff) != 0) return false;
    for (unsigned i = 0; i < 1000; i++) {
        int token = xfer(0xff);
        if (token == 0xff) continue;
        return token == 0xfe && read_bytes(data,18) && extent_register(data);
    }
    return false;
}

const char *sd_identity_error(uint8_t cid[16])
{
    uint8_t reg[18];
    if (!s_info.v2 || !s_info.ccs || !s_info.sectors ||
        (s_info.ocr & 0xc0000000u) != 0xc0000000u)
        return "Card did not report a ready SDHC or SDXC volume.";
    if (!spi_cfg(0,s_div_fast)) return "Could not select the SD card.";
    if (!extent_read_register(9,reg) || (reg[0]>>6)!=1)
        return "Cannot verify the SD capacity register (CSD).";
    uint32_t size = ((uint32_t)(reg[7]&63)<<16) | reg[8]<<8 | reg[9];
    if (((uint64_t)size+1)*1024 != s_info.sectors)
        return "SD capacity changed between reads.";
    if (!extent_read_register(10,reg))
        return "Cannot verify the SD identity register (CID).";
    if (!reg[0] || reg[0]==0xff)
        return "SD card reports an unsupported manufacturer ID.";
    memcpy(cid,reg,16);
    return NULL;
}

bool sd_extent_identity(uint8_t cid[16])
{
    return sd_identity_error(cid)==NULL;
}

bool sd_extent_fresh(uint32_t lba, uint8_t *buf)
{
    return s_info.ccs && lba < s_info.sectors && card_read(lba,buf);
}
