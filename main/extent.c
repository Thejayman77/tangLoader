#include "extent.h"
#include <stdlib.h>
#include <string.h>

/* CMD9/10 data block CRC16 and the embedded register CRC7 + end bit. */
bool extent_register(const uint8_t d[18])
{
    uint16_t crc = 0;
    uint8_t c7 = 0;
    for (unsigned i = 0; i < 16; i++) {
        crc ^= (uint16_t)d[i] << 8;
        for (int bit = 7; bit >= 0; bit--) {
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
            if (i < 15)
                c7 = ((c7 << 1) & 127) ^ ((((c7 >> 6) ^ (d[i] >> bit)) & 1) ? 9 : 0);
        }
    }
    return d[15] == (c7 << 1 | 1) && crc == (d[16] << 8 | d[17]);
}
