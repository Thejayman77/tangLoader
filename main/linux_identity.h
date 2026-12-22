#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>

#ifndef LINUX_ID_PATH
#define LINUX_ID_PATH "/cores/linux.id"
#endif

/* Only provisioning may create this file. Never learn pins from launch media.
 * TLID v1, reserved zero bytes, CID, ext4 UUID, little-endian CRC32.
 * The trusted boundary is the controller store. CRC detects damaged records. */
static inline uint32_t linux_id_crc(const uint8_t *record)
{
    uint32_t crc = UINT32_MAX;
    for (unsigned i = 0; i < 40; ++i) {
        crc ^= record[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return ~crc;
}

static inline bool linux_read_identity(const char *path, uint8_t cid[16], uint8_t uuid[16])
{
    uint8_t record[45];
    FILE *fp = fopen(path, "rb");
    if (!fp) return false;
    size_t n = fread(record, 1, sizeof record, fp);
    bool exact = n == 44 && feof(fp) && !ferror(fp);
    if (fclose(fp) || !exact || memcmp(record, "TLID\1\0\0\0", 8)) return false;
    uint32_t crc = linux_id_crc(record);
    for (unsigned i = 0; i < 4; ++i)
        if (record[40+i] != (uint8_t)(crc >> (8*i))) return false;
    for (unsigned off = 8; off <= 24; off += 16) {
        unsigned any = 0, all = 255;
        for (unsigned j = off; j < off+16; ++j) {
            any |= record[j];
            all &= record[j];
        }
        if (!any || all == 255) return false;
    }
    memcpy(cid, record+8, 16);
    memcpy(uuid, record+24, 16);
    return true;
}

static inline bool linux_identity(uint8_t cid[16], uint8_t uuid[16])
{
    return linux_read_identity(LINUX_ID_PATH, cid, uuid);
}
