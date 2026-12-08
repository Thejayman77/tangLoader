#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The system-ROM check before a launch configures the FPGA (menu.c
 * launch(); docs/CORE_PROTOCOL.md, "System ROMs"), with the board's
 * operations passed in so the decision can be tested on the host. */
typedef struct {
    bool (*kept)(int id, uint8_t *d);                                   /* storage_sys_get */
    bool (*check)(const uint8_t *d, const char *path, char *msg, size_t n); /* card_sysrom_check */
    int (*running_core)(void);                                          /* the shell core id on the FPGA, -1 unknown */
    bool (*load_menu)(void);                                            /* put the menu core back */
} sysflow_ops_t;

#define SYSFLOW_MENU_CORE_ID 0x01

/* True: no kept descriptor, or every ROM is there; launch on. False: msg
 * says why, and the menu core is on the FPGA again (loaded here when
 * anything else was there, e.g. a core loaded just to read its descriptor
 * at its first start), so the failed-launch screen can be shown.
 * *menu_loaded says whether it had to be loaded. */
bool sysflow_precheck(const sysflow_ops_t *o, int id, const char *path, char *msg, size_t n, bool *menu_loaded);
