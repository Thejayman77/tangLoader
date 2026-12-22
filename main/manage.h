#pragma once
#include "sdplan.h"
typedef struct {
    char lines[10][60];
    uint8_t sector[512];
    bool saved;
} sd_report;
void sd_inspect(sd_report *r);
