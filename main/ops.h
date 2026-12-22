#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Every JTAG operation goes through here: one at a time (console and web
 * share the bus), and only after a passive probe shows TCK/TMS/TDI are not
 * driven by the BL616. msg gets a one-line result for the web UI; details go
 * to the console log. */

typedef struct {
    bool bus_clear;
    bool sampled;          /* the probe ran (false: the JTAG lock was taken, nothing measured) */
    uint32_t idcode, status, usercode;
    int flash_core;        /* core id last written to FPGA flash by tangLoader, -1 unknown */
    uint32_t flash_crc;    /* its data crc32 */
    bool busy;
} ops_state_t;

void ops_init(void);
bool linux_image_live(void);
/* link.c only: hold the ops lock while it opens or closes a USB bridge session. */
void ops_link_lock(void);
void ops_link_unlock(void);
/* Take the ops lock for a controller restart; false while JTAG work runs. */
bool ops_try_hold(int ms);
bool ops_busy(void);
bool ops_probe(bool verbose);
bool ops_idcode(bool force, uint32_t *id);
bool ops_status(bool force, ops_state_t *st);
bool ops_load(int id, bool force, char *msg, size_t n);
bool ops_flash_write(int id, bool tail, bool force, char *msg, size_t n);
bool ops_flash_verify(int id, bool force, char *msg, size_t n);
bool ops_flash_id(bool force, char *msg, size_t n);
int ops_flash_backup(int id, uint32_t len, bool force, char *msg, size_t n);
/* Accepted build -> core 0 + boot default: move core id into slot 0, write it to
 * FPGA flash and verify. */
bool ops_promote(int id, char *msg, size_t n); /* swaps id with core 0, then writes flash */
bool ops_swap(int a, int b, char *msg, size_t n);  /* reorder; the flash record follows its core */
bool ops_reload(bool force, char *msg, size_t n);
bool ops_erase(bool force, char *msg, size_t n); /* blank the FPGA (tests the menu task's recovery) */
void ops_flash_record(int *core, uint32_t *crc); /* from NVS */
/* User data register scan through the core's GW_JTAG (ER1 = IR 0x42,
 * ER2 = IR 0x43 only). Scans out[i] for i < n (bits <= 32), stores what was
 * captured in in[i]. Leaves the TAP in Test-Logic-Reset. */
bool ops_user_scan(uint8_t ir, const uint32_t *out, uint32_t *in, int n, int bits, char *msg, size_t len);
/* Hold the ops lock and the JTAG lines across several shell operations
 * (probe once, attach, TAP in Run-Test/Idle). end resets the TAP and releases. */
typedef enum {
    OPS_OTHER, OPS_POLL, OPS_WEB_WRITE, OPS_CRC, OPS_ART, OPS_BG, OPS_INFO,
    OPS_LIBRARY, OPS_SAVE, OPS_USERS
} ops_user_t;
typedef enum { OPS_OK, OPS_BUSY, OPS_BUS } ops_result_t;
ops_result_t ops_session_try(ops_user_t user, unsigned timeout_ms, char *msg, size_t n);
/* Menu service only. Take the mutex without driving JTAG. Each enclosed
 * session still probes, attaches and releases the lines normally. */
bool ops_menu_reserve(ops_user_t user);
void ops_menu_release(void);
void ops_lock_times(char *out, size_t n);
void ops_lock_reset(void);
bool ops_session_begin(char *msg, size_t n);
void ops_session_end(void);
/* Counter bumped by every operation that reloads or erases the FPGA (load, reload,
 * promote, flash id/verify/write/backup): a change means the running core restarted. */
uint32_t ops_generation(void);
/* Called while holding a session after a shell protocol/transport failure.
 * Bumps ops_fault_generation() (the menu redraws), NOT ops_generation():
 * a glitch must not look like a core reload (that would stop saves). */
void ops_session_fault(void);
uint32_t ops_fault_generation(void);
/* true while the last session attempt failed the passive line probe
 * (the Nano unpowered or its lines held): the FPGA may be gone */
bool ops_bus_lost(void);
/* cb runs whenever the running core is about to be replaced or erased (a
 * load, a flash write): what was kept for the game running there goes */
void ops_on_replace(void (*cb)(void));

bool ops_force_menu(int id,char *msg,size_t n);
bool ops_blank_menu(char *msg,size_t n);

bool ops_silent_menu(unsigned offer,char *msg,size_t n);
