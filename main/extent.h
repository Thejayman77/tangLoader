#pragma once
#include <stdbool.h>
#include <stdint.h>

struct extent {
    uint32_t base, count;
    uint8_t cid[16];
};
bool extent_register(const uint8_t data[18]);
