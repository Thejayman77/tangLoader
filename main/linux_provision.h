#pragma once
#include "linux_identity.h"
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

/* Caller holds the ops lock or is in single-threaded startup.
 * Never replace a different or damaged record. No SD I/O here. */
static inline bool linux_id_equal(const char *path, const uint8_t pins[32])
{
    uint8_t cid[16], uuid[16];
    return linux_read_identity(path, cid, uuid) &&
           !memcmp(cid, pins, 16) && !memcmp(uuid, pins+16, 16);
}

static inline bool linux_store_identity(const char *target,const uint8_t pins[32])
{
    const char *tmp = LINUX_ID_PATH ".tmp";
    int old = open(target, O_RDONLY);
    if (old >= 0)
        return close(old) == 0 && linux_id_equal(target, pins);
    if (errno != ENOENT) return false;
    if (unlink(tmp) && errno != ENOENT) return false;
    uint8_t record[44] = {'T','L','I','D',1};
    memcpy(record+8, pins, 32);
    uint32_t crc = linux_id_crc(record);
    for (unsigned i = 0; i < 4; ++i)
        record[40+i] = (uint8_t)(crc >> (8*i));
    int fd = open(tmp, O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) return false;
    bool ok = write(fd, record, sizeof record) == (ssize_t)sizeof record && fsync(fd) == 0;
    if (close(fd) || !ok || !linux_id_equal(tmp, pins) || rename(tmp, target)) {
        unlink(tmp);
        return false;
    }
    return linux_id_equal(target, pins);
}

static inline bool linux_provision(const uint8_t pins[32])
{
    int prior=open(LINUX_ID_PATH ".setup64",O_RDONLY);
    if(prior>=0){close(prior);return false;}
    if(errno!=ENOENT)return false;
    int pending=open(LINUX_ID_PATH ".setup",O_RDONLY);
    if(pending>=0){close(pending);return false;}
    return errno==ENOENT && linux_store_identity(LINUX_ID_PATH,pins);
}
