/* host test stub (tools/storage_test.c): the reader's types; decompression is not tested */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef uint32_t mz_uint32;
typedef struct { int unused; } tinfl_decompressor;
typedef enum { TINFL_STATUS_FAILED = -1, TINFL_STATUS_DONE = 0, TINFL_STATUS_NEEDS_MORE_INPUT = 1, TINFL_STATUS_HAS_MORE_OUTPUT = 2 } tinfl_status;
#define TINFL_LZ_DICT_SIZE 32768
#define TINFL_FLAG_HAS_MORE_INPUT 2
#define tinfl_init(r) ((void)(r))
static inline tinfl_status tinfl_decompress(tinfl_decompressor *r, const uint8_t *in, size_t *in_n, uint8_t *start,
                                            uint8_t *next, size_t *out_n, mz_uint32 flags)
{
    (void)r, (void)in, (void)in_n, (void)start, (void)next, (void)out_n, (void)flags;
    return TINFL_STATUS_FAILED;
}
