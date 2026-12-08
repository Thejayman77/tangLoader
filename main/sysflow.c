/* The system-ROM check before a launch: see sysflow.h. */
#include "sysflow.h"

#include "sysrom.h"

bool sysflow_precheck(const sysflow_ops_t *o, int id, const char *path, char *msg, size_t n, bool *menu_loaded)
{
    static uint8_t d[SYSROM_DESC_LEN];
    *menu_loaded = false;
    if (n) msg[0] = 0;
    if (!o->kept(id, d) || o->check(d, path, msg, n)) return true;
    /* the failed-launch screen needs the menu core: anything else (or not
     * knowing) puts it back */
    if (o->running_core() != SYSFLOW_MENU_CORE_ID) *menu_loaded = o->load_menu();
    return false;
}
