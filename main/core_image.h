#pragma once
#include <stdint.h>

/* A core file (/cores/<id>.tlc) = 128-byte header + payload.
 * Payload = the configuration bits (every non-comment .fs line concatenated,
 * packed MSB first, i.e. file bit order), either raw-deflate compressed
 * (comp_format 1) or stored (comp_format 0).
 * Producers: web page (browser CompressionStream), tools/fs2core.py,
 * and 'flash backup' (stored). Must match all three. */
#define CORE_MAGIC        0x32434C54u /* "TLC2" little-endian */
#define CORE_FMT_STORED   0
#define CORE_FMT_DEFLATE  1
#define CORE_MAX_DATA     0x100000u   /* sanity limit (GW2AR-18: 907418) */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t data_len;    /* bytes of configuration data after decompression */
    uint32_t data_crc32;  /* zlib crc32 of the decompressed data */
    uint32_t checksum;    /* .fs header CheckSum (sent after XFER_WRITE) */
    uint32_t usercode;    /* .fs header UserCode (READ_USERCODE after load) */
    uint32_t idcode;      /* device IDCODE (0 = unchecked) */
    uint32_t comp_len;    /* payload bytes in the file */
    uint32_t comp_format; /* CORE_FMT_* */
    char name[64];        /* NUL-terminated label */
    char created[32];     /* .fs "Created Time" */
} core_header_t;

_Static_assert(sizeof(core_header_t) == 128, "core header must be 128 bytes");
