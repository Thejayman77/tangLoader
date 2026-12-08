#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Arcade sets from MAME zips (tangCade docs/LOADING.md). The core's set
 * list (AS1 text at core registers 0x4800-0x5FFF) says which files each set
 * needs and where each goes in the stream; the S3 finds them in the zip by
 * CRC-32 and size, inflates and checks them into one buffer, then streams
 * them. This file is the part with no card or shell in it (host-tested by
 * tools/arcade_test.c); cardfs.c drives it. */

#define AS1_REG 0x4800
#define AS1_BYTES 6144           /* 0x4800-0x5FFF */
#define AS1_MAX_SETS 255
#define AS1_MAX_FILES 320        /* every file line of the list: 6 KB of text holds fewer */
#define AS1_SET_FILES 64
#define AS1_SET_BYTES 1048576u   /* a set's files, all together */
#define AS1_STREAM_END 0x200000u /* the system-ROM range starts here */
#define AS1_MAX_ZIPS 4           /* other zips a set names */
#define AS2_MAX_OPT 8            /* optional files a set may have: 0xB0A has 8 bits */

typedef struct {
    char name[33];
    uint32_t crc, size;
    uint32_t addr[4];
    int naddr;
    uint8_t opt; /* AS2: the line started with '?': optional (loaded when found, skipped when absent) */
} as1_file_t;

typedef struct {
    char name[17], title[49];
    char zip[AS1_MAX_ZIPS][17];
    int nzip;
    int first, nfiles; /* its files: list.file[first .. first + nfiles - 1] */
    int nopt;          /* how many of them are optional (AS2), at most AS2_MAX_OPT */
    uint32_t bytes;    /* their sizes added up */
} as1_set_t;

typedef struct {
    int nsets, nfiles;
    as1_set_t set[AS1_MAX_SETS];
    as1_file_t file[AS1_MAX_FILES];
} as1_list_t;

/* Parse the text in t[0..n) (it ends at the first NUL or at n). 0: not a
 * set list (neither "AS1\n" nor "AS2\n" at the start); -1: broken, *bad_line the first
 * broken line (1 = the first line; 0 = a rule over the whole list); else
 * the number of sets. A broken list is never used in part. */
int as1_parse(const uint8_t *t, size_t n, as1_list_t *out, int *bad_line);
/* AS2 (tangCade galaga/docs/DESIGN.md "Optional files"): AS1 plus one thing,
 * a file line may start with '?': that file is optional. In AS1 '?' stays an
 * ordinary name character. Firmware before AS2 reads an AS2 list as no set
 * list, so it never runs such a set with the wrong meaning. */
/* The set named name (case ignored), -1 none. */
int as1_find(const as1_list_t *l, const char *name);
/* The "set=" lines in t[0..n) (to the first NUL or n): a count for the web
 * page, from text that need not end in a NUL. */
int as1_count_sets(const uint8_t *t, size_t n);

/* ---- zips ---- */

/* A file to read from: the card on the S3, memory in the host test. */
typedef struct {
    void *ctx;
    uint32_t size;
    bool (*read)(void *ctx, uint32_t off, void *dst, uint32_t n); /* all n bytes, or false */
    bool exists; /* the file is there (it may be empty: then "not a zip"); false only when not found */
} arc_src_t;

/* Inflate a raw deflate stream of csize bytes at off into out, which must
 * come out exactly size bytes. Implemented by main/arcinf.c (the ROM's
 * tinfl) on the S3 and by the host test. */
enum { ARC_INF_OK = 0, ARC_INF_READ = 1, ARC_INF_DAMAGED = 2, ARC_INF_LONG = 3, ARC_INF_SHORT = 4 };
int arc_inflate(const arc_src_t *s, uint32_t off, uint32_t csize, uint8_t *out, uint32_t size);

/* Fill buf (l->set[set].bytes long) with the set's files, in list order,
 * from the zips src[0..nsrc) (src[0] the game's own zip, then the set's
 * other zips; one not found has exists false; one that is there but empty
 * or not a zip fails), each found by CRC-32 and size and
 * checked after inflating. zipname[i] names src[i] in messages. False: why
 * in msg, e.g. "pacman.zip: missing pacman.6e".
 * An optional file: present[k] (k = its place in the set; NULL: not asked)
 * 1 when loaded, 0 when absent (no zip holds a member of its CRC and size,
 * nor one of its name): its room in buf is zeroed and it is not an error.
 * Present but wrong (a member of its name, another CRC or size; damaged;
 * its zip unreadable) fails, as for any file. */
bool arc_extract(const as1_list_t *l, int set, const arc_src_t *src, const char *const *zipname, int nsrc,
                 uint8_t *buf, uint8_t *present, char *msg, size_t n);

/* Where each file starts in that buffer: the files in list order, back to back. */
uint32_t arc_file_offset(const as1_list_t *l, int set, int k);

/* ---- the library: which arcade core runs a zip ---- */

/* One stored core with system Arcade and a kept, valid set list. */
typedef struct {
    int id;          /* stored core id */
    uint32_t rank;   /* core_meta_t.rank */
    const as1_list_t *list;
} arc_core_t;

/* The core that runs file (a .zip whose name, without .zip, is a set in its
 * list; case ignored): the highest rank of those naming it, ties to the
 * lowest id (as a system's main core is picked). Its index in c, -1 none;
 * *set its set number in that core's list. */
int arc_claim(const arc_core_t *c, int n, const char *file, int *set);

/* The set's lines are the same in two lists (name, title, other zips,
 * every file line in order, its optional mark included): the kept list
 * still describes the core. */
bool arc_set_equal(const as1_list_t *a, int sa, const as1_list_t *b, int sb);
