#pragma once
#include <stdatomic.h>
#include <strings.h>
#include "storage.h"
#include "linux_slot.h"

// The web manager can replace a slot or change Main while the menu is open.
// Never wait on the menu or ops mutex to acquire this guard.
extern atomic_flag dos_switch;
static inline bool dos_try_begin(void)
{
    return !atomic_flag_test_and_set(&dos_switch);
}
static inline void dos_end(void)
{
    atomic_flag_clear(&dos_switch);
}

// The system assignment is the user's declaration for a new image. If a
// CRC-matched hardware ID is already known, it must agree with DOSPGA.
static inline bool dos_candidate(int id, const char *system, const core_header_t *h)
{
    if (id <= 0 || id > CORE_ID_MAX || strcasecmp(system, "DOSPGA") ||
        !h || h->magic != CORE_MAGIC || linux_slot(id, h)) return false;
    int hw = storage_hwid(id);
    return hw == -1 || hw == 5;
}

static inline bool dos_still_main(int id, uint32_t displayed_crc)
{
    core_header_t h;
    core_meta_t meta;
    return storage_header(id, &h) && h.data_crc32 == displayed_crc &&
           storage_meta_get(id, &meta) && dos_candidate(id, meta.sys, &h) &&
           storage_system_core("DOSPGA") == id;
}
