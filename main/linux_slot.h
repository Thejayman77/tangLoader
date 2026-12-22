#pragma once
#include "storage.h"
#define LINUX_KEYBOARD_MSG "Connect a full-speed USB keyboard. F12 exits Linux."
static inline bool linux_slot(int id, const core_header_t *h)
{
    return id > 0 && id <= CORE_ID_MAX && h && h->magic == CORE_MAGIC &&
           h->data_len == 907418u && h->data_crc32 == 0x86ce652du &&
           h->usercode == 0xc6b0u;
}
