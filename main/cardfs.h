#pragma once
#include <stdbool.h>
#include "ops.h"
#include <stddef.h>
#include <stdint.h>

/* The FPGA's SD card, reached through the running core's shell.
 * Each call is one ops session: probe, attach, shell check, card init, work,
 * release. Volumes: "0:" = first FAT partition, "1:" = partition 2. */

typedef void (*card_ls_cb)(const char *name, uint32_t size, bool dir, void *ctx);

bool card_info(char *out, size_t n);
/* Menu home screen: is the card read last still in? 1 yes, 0 removed or
 * changed, -1 could not check (busy, no shell). One short session. */
int card_check(void);
/* One card session: 1 the file is there, 0 it is not, -1 the card could not be read (msg). */
int card_file_exists(const char *path, char *msg, size_t n);
bool card_ls(const char *path, card_ls_cb cb, void *ctx, char *msg, size_t n);
bool card_dump(uint32_t lba, char *msg, size_t n);
/* Stream blocks into the core and compare the core's {count,sum} report
 * with the same blocks read through the buffer (shelltest core only). */
bool card_stream_test(uint32_t lba, uint32_t count, char *msg, size_t n);
bool card_shell_status(char *msg, size_t n); /* ID, STATUS, INFO, menu flag */
bool card_menu_clear(char *msg, size_t n);
bool card_shell_stress(int n, char *msg, size_t len); /* random buffer writes + read-back */
/* Stream a card file into the running core (core_ctrl[0] held meanwhile;
 * the exact length at core register 0xB04 first), then check that
 * core_status has all of status_ok_mask set (docs/CORE_PROTOCOL.md,
 * "Loading a file"). */
typedef struct { uint8_t key[32]; bool reinstall; } linux_approval;
int card_setup_preview(linux_approval *request,char *msg,size_t n);
bool card_setup_install(const linux_approval *request,char *msg,size_t n);
bool card_launch(const char *path, uint32_t status_ok_mask, char *msg, size_t n);
/* card_launch also streams the core's system ROMs (sysrom.h) first, and with
 * path "" launches a core that has them with no file (length 0). */
const char *card_launch_reason(void); /* a system ROM's problem in the last launch, naming the file; "" none */
/* the last launch's core: 1 has a system-ROM descriptor (*d set), 0 none, -1 unknown */
int card_launch_sysdesc(const uint8_t **d);
/* Step 1 before the core is configured, from a kept descriptor: each ROM on
 * the file's volume (or, with path "", the first volume with its folder)
 * exists with its exact size. False with the reason in msg (and
 * card_launch_reason) when not. */
bool card_sysrom_check(const uint8_t *desc, const char *path, char *msg, size_t n);
/* Arcade sets (a .zip to card_launch; arcade.h, tangCade docs/LOADING.md).
 * card_zip_preflight: before the core is configured, from its kept set list
 * (storage_sets_get): the set named by the zip, every file found, inflated
 * and checked, kept for the launch to follow; false with the reason in msg
 * and card_launch_reason(). card_zip_forget: the kept files go (the game was
 * left). card_launch_sets: what the running core's list was at the last zip
 * launch (STORAGE_SETS_OK with text, STORAGE_SETS_BAD with a reason, NONE:
 * not read), to keep. card_sets_read: the running core's list (inside a card
 * or ops session): 1 read, 0 no answer at 0x4800, -1 read failed. */
bool card_zip_preflight(const uint8_t *kept, const char *path, char *msg, size_t n);
void card_zip_forget(void);
/* Clear high scores: the next arcade launch (the in-game menu's, as Reset game)
 * streams the core's blank (0xFF) into its save instead of restoring it; then
 * save_clear() writes the blank file. */
void card_arcade_clear_next(void);
int card_launch_sets(const uint8_t **text, const char **reason);
int card_sets_read(uint8_t *t);
/* core_status and core_info[15:0] seen at the end of the last card_launch */
uint32_t card_launch_status(void);
uint32_t card_launch_info(void);
bool card_launch_streamed(void); /* the last card_launch got the whole file to the core */
int card_launch_core_id(void); /* the core that took the last card_launch (shell core id), -1 unknown */
/* the last card_launch's core said "cannot run" (bit 1): its own message
 * (registers 0xB20-0xB3F, read before the menu core replaces it), "" if none */
const char *card_launch_core_msg(void);
/* Per-game options (coreopt.h): <rom dir>/OPTS/NAME.Cnn for shell core id
 * core. Each one card session. read: "" when there is none. write: text ""
 * deletes it (all Auto). */
bool card_gameopt_read(const char *rom, int core, char *out, size_t cap, char *msg, size_t n);
bool card_gameopt_write(const char *rom, int core, const char *text, char *msg, size_t n);
/* Battery save file next to the ROM (docs/SAVES.md); needs the game core's
 * shell (v4). The only card write. */
bool card_save_write(const char *rom, const uint8_t *data, int len, char *msg, size_t n);
bool card_save_test(char *msg, size_t n); /* write/read-back/delete a scratch save */

/* For other card users (state.c): one card session (ops session, shell check,
 * card init) around FatFs calls; writes only while enabled (shell v4). */
bool card_begin_for(ops_user_t user, char *msg, size_t n);
bool card_begin(char *msg, size_t n);
bool card_importing(void);
void card_end(void);
void card_write_enable(bool on);
const char *card_fr_str(int r);
