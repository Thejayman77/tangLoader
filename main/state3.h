#pragma once
/* Save-state format 3 (docs/STATES.md "Format 3"): the parts that need no
 * hardware, so a host test (tools/state3_test.c) can check them: the core's
 * region descriptor, the file header, and the checks a load makes before it
 * touches the core. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ST3_FORMAT2 2
#define ST3_FORMAT 3
#define ST3_MAX_REG 5
#define ST3_MAX_SECTORS 181
#define ST3_DESC_LEN 64
enum { ST3_CHAIN = 1, ST3_WIN = 2, ST3_PREVIEW = 3, ST3_PALETTE = 4 };

/* the header's start, the same in formats 2 and 3 */
typedef struct __attribute__((packed)) {
    char magic[4];      /* "TLST" */
    uint16_t format;
    uint16_t core_ver;  /* engine version, register 0xD03 */
    uint16_t bits;      /* chain length */
    uint16_t rsvd;
    uint32_t info;      /* format 2: core_info; format 3: ROM CRC-32 */
    uint32_t rom_size;  /* format 2: file size; format 3: the media length the core reports */
    int64_t time;       /* unix seconds, 0 unknown */
    char rom[64];       /* file name, for people */
} st_hdr_t;

typedef struct __attribute__((packed)) {
    uint8_t kind, flags; /* no flags are defined: 0 */
    uint16_t addr;       /* core register address */
    uint32_t len;        /* bytes */
    uint32_t sector;     /* first file sector */
} st3_reg_t;

/* The preview block (header version 1): the screen the state was saved on,
 * one byte per pixel (an index into its palette, `bits` wide), `rows` rows
 * of `width`, from file sector `sector`; its palette (4 bytes per color: R,
 * G, B, 0) in the sector `pal_sector`. Every core's picture is described
 * the same way, so the browser needs nothing per core. sum: CRC-32 over the
 * block's first 20 bytes, then the palette (header version 2; version 1
 * also summed the pixels between them). A damaged or
 * missing preview never stops a load. */
typedef struct __attribute__((packed)) {
    uint8_t present, bits;   /* bits: index width, 1-7 */
    uint16_t width, rows;
    uint16_t pal_len;        /* bytes: 4 << bits */
    uint32_t sector, len;    /* len = width x rows */
    uint32_t pal_sector;
    uint32_t sum;
} st3_prev_t;

typedef struct __attribute__((packed)) {
    st_hdr_t h;
    uint8_t core_id, bs, sc, nreg;
    uint32_t sum;        /* CRC-32 (zlib) over every machine region's bytes, in table order */
    st3_reg_t reg[ST3_MAX_REG];
    uint8_t hver;        /* 0: files from before previews (no block below); 1: preview block, sum with the pixels; 2: sum without them */
    st3_prev_t pv;
} st3_hdr_t;

/* The running core's engine, as it describes itself. reg/nreg/sectors are
 * the machine's regions only; the preview, if the core has one, is apart. */
typedef struct {
    int core_id, ver, bits, nreg;
    st3_reg_t reg[ST3_MAX_REG];
    uint32_t crc, len, sectors;
    uint8_t bs, sc;
    bool has_pv;
    uint16_t pv_addr, pv_width, pv_rows; /* read window, width, maximum rows */
    uint32_t pv_stream;                  /* stream address for showing one */
    uint8_t pv_bits;                     /* index width */
    uint16_t pal_addr, pal_len;          /* its palette's window: 4 bytes per color */
} st3_eng_t;

/* The descriptor (64 bytes from 0xD20; version 1, or 2 with an optional
 * preview entry) with the chain length: fills e's regions, sectors and
 * preview. false (why says) unless it checks out. */
bool st3_parse_desc(const uint8_t *d, int bits, st3_eng_t *e, char *why, size_t n);
uint32_t st3_crc32(uint32_t crc, const uint8_t *p, size_t n); /* zlib: start with 0 */
/* CRC-32 over the regions of a file image (sector 0 the header) */
uint32_t st3_sum(const st3_reg_t *reg, int nreg, const uint8_t *file);
/* Fills the identity, region table and sum (not time or name). */
void st3_fill(st3_hdr_t *h, const st3_eng_t *e, const uint8_t *file);
/* A file image of fsize bytes (have of them in memory) against the running
 * core: header, identity, region table, size, sum. Nothing is written. */
bool st3_check(const uint8_t *file, uint32_t have, uint32_t fsize, const st3_eng_t *e, char *msg, size_t n);
/* Which save-state path the running core gets, from its shell core id read
 * in the operation's own session: the NES (0x02) its format 2, any other
 * core format 3 (its descriptor decides), no id (-1) nothing. */
enum { ST3_PATH_NONE = -1, ST3_PATH_NES = 2, ST3_PATH_GENERIC = 3 };
int st3_path(int core_id);
/* A file's header alone looks like a format-3 state (for slot lists). */
bool st3_plausible(const st3_hdr_t *h, uint32_t fsize);
/* Saving: the preview block for `rows` rows already in file at sector
 * e->sectors (header version 1; rows 0 = no preview). */
void st3_fill_preview(st3_hdr_t *h, const st3_eng_t *e, int rows, const uint8_t *file);
/* File sectors a save with a preview of `rows` rows takes. */
uint32_t st3_sectors_with(const st3_eng_t *e, int rows);
/* A file's preview block alone (the header): present, in bounds, inside a
 * file of fsize bytes. The browser streams a picture checked this far. */
bool st3_preview_meta_ok(const st3_hdr_t *h, uint32_t fsize, char *why, size_t n);
/* A file's preview whole: the block, its sum right (have bytes in memory
 * from sector 0); with e (in a game) also the running core's picture
 * format. false (why says): not shown. */
bool st3_preview_ok(const uint8_t *file, uint32_t have, uint32_t fsize, const st3_eng_t *e, char *why, size_t n);
