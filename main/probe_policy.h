#pragma once
#include <stdbool.h>

/* Only pins the S3 will drive can contend with another output. TDO is
 * input-only on the S3, including when its voltage suggests a weak driver. */
static inline bool probe_blocks_attach(bool input_only, int delta_mv)
{
    return !input_only && delta_mv < 150;
}
