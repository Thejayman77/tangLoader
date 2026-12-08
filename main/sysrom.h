#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* System ROMs a core needs at every launch (docs/CORE_PROTOCOL.md, "System
 * ROMs"): the core's read-only descriptor at core registers 0xF00-0xFBF,
 * "SR1\n" then one "path=size@address\n" per ROM (size decimal, stream
 * address hex). The S3 streams each file whole to its address while the
 * core is held, before the media length and the file. */

#define SYSROM_DESC_LEN 192
#define SYSROM_MAX 4
#define SYSROM_PATH 96

typedef struct {
    char path[SYSROM_PATH]; /* from the root of a card volume, no volume prefix */
    uint32_t size;          /* exact file size in bytes */
    uint32_t addr;          /* stream address, inside 0x200000-0x3FFFFF */
} sysrom_t;

/* Parse a descriptor block. 0: no descriptor (text not starting with SR1);
 * -1: a line breaks the format (the launch must stop); else the count. */
int sysrom_parse(const uint8_t *d, size_t n, sysrom_t *out, int max);

/* Read the running core's descriptor (inside an ops session, shell v3+).
 * 0: the core does not answer at 0xF00 (no system ROMs); 1: read into d;
 * -1: it answers but the block could not be read. */
int sysrom_read_core(uint8_t d[SYSROM_DESC_LEN]);

/* A card folder that holds some stored core's system ROMs, from the kept
 * descriptors (storage_sys_get): hidden from game browsing. path is
 * "N:/A/B" or "N:/A/B/" (any volume), compared without case. */
bool sysrom_hidden_dir(const char *path);
void sysrom_hidden_drop(void); /* a descriptor was kept or cleared: rebuild on next use */
/* changes whenever the hidden folders may have: lists built from them
 * (rominfo's ROM folders) compare it */
uint32_t sysrom_gen(void);
