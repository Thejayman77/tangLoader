#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "core_image.h"

#define CORE_ID_MAX 99

bool storage_init(void); /* mount LittleFS on the "cores" partition (initializes only fully erased storage) */
void storage_usage(size_t *total, size_t *used);

/* Calls cb for each valid core, in id order. */
typedef void (*core_list_cb)(int id, const core_header_t *h, void *ctx);
void storage_list(core_list_cb cb, void *ctx);
bool storage_header(int id, core_header_t *h);
bool storage_delete(int id);
bool storage_move(int from, int to); /* replaces 'to' */
bool storage_swap(int a, int b);     /* exchange two ids (either may be empty) */
int storage_free_id(void); /* lowest unused id >= 1, or -1 */
/* Bumped by every store, delete, move and swap (the menu refreshes its list). */
uint32_t storage_gen(void);

/* Streaming reader: yields the decompressed configuration data. */
typedef struct core_reader core_reader_t;
core_reader_t *core_open(int id, core_header_t *h_out);
/* Next chunk of decompressed data; returns length, 0 at end, -1 on error.
 * *data stays valid until the next call. */
int core_next(core_reader_t *r, const uint8_t **data);
void core_close(core_reader_t *r);

/* Upload: write the raw core file (header + payload) in pieces, then commit.
 * Commit validates the header, decompresses everything and checks length and
 * CRC before moving the file into place as <id>.tlc (id < 0: pick a free id).
 * Returns the id, or -1 with a reason in err. */
FILE *storage_upload_begin(void);
int storage_upload_commit(FILE *f, int id, char *err, size_t errlen);
void storage_upload_abort(FILE *f);

/* Per-core metadata (docs/CORE_PROTOCOL.md section 7), in /cores/<id>.meta
 * next to the core so it can change without rewriting the core. It follows
 * its core through delete, swap and move.
 *   types: the file extensions the core opens, lower case, comma separated,
 *          no dots ("nes", "a26,bin"); empty = opens no files
 *   db:    libretro database / thumbnail system name for ROM info
 *          ("Nintendo - Nintendo Entertainment System"); empty = none
 *   sys:   the system the core plays, as the loader's home screen names it
 *          ("NES"); empty = the core is not on the home screen (a test build:
 *          the web page, the SD card browser and /api/play still reach it)
 *   rank:  which core the home screen launches for its system (its main
 *          core): the highest rank, ties to the lowest id (sysmain.h). The
 *          first core given a system is main, a later one does not take over
 *          (storage_make_default does, with one write), and when the main
 *          core is deleted or leaves, the next-highest rank takes over. */
#define CORE_TYPES_MAX 64
#define CORE_DB_MAX 64
#define CORE_SYS_MAX 32
#define CORE_LABEL_MAX 64
typedef struct {
    char types[CORE_TYPES_MAX];
    char db[CORE_DB_MAX];
    char sys[CORE_SYS_MAX];
    uint32_t rank;
    char label[CORE_LABEL_MAX]; /* display name; empty uses the image header */
} core_meta_t;
bool storage_meta_get(int id, core_meta_t *m); /* false (m zeroed) when the core has none */
/* Normalises types (lower case, [a-z0-9] only, no dots or duplicates); false
 * with a reason when the result would not fit or db has a control character. */
bool storage_meta_set(int id, const core_meta_t *m, char *err, size_t errlen);
void storage_meta_clear(int id);
/* The system's main core (core_meta_t.rank), -1 when no core has that system. */
int storage_system_core(const char *sys);
bool storage_is_main(int id); /* core id has a system and is its main core */
/* Make core id its system's main core; false with a reason (no system set). */
bool storage_make_default(int id, char *err, size_t errlen);
/* Stored cores whose types include the file's extension, lowest id first.
 * Returns how many (up to max in ids). */
int storage_cores_for(const char *filename, int *ids, int max);
bool storage_meta_claims(const core_meta_t *m, const char *filename);

/* The core's options descriptor (coreopt.h) as read at its last launch,
 * kept with the image's CRC (a replaced core's is not returned), for when
 * that core is not running: the failed-launch screen and the web page. */
#define STORAGE_DESC_LEN 192
void storage_desc_put(int id, const uint8_t *d);
bool storage_desc_get(int id, uint8_t *d);
/* The core's system-ROM descriptor (sysrom.h) as read at its last launch,
 * kept the same way (/cores/NN.sys): checked before the core is configured,
 * and its folders hidden from game browsing. NULL: the core said it has none
 * (kept as that answer). storage_sys_known: this image has answered either
 * way (a core never started may have system ROMs: the home screen offers
 * to start it bare until it has). */
void storage_sys_put(int id, const uint8_t *d);
bool storage_sys_get(int id, uint8_t *d);
bool storage_sys_known(int id);

/* An arcade core's set list (arcade.h, AS1 at core registers 0x4800), kept
 * with the image's CRC (/cores/NN.sets) so the library knows its games
 * without running it (tangCade docs/LOADING.md, "Kept lists"):
 *   STORAGE_SETS_OK   read and valid: text (AS1_BYTES, NUL-padded) holds it;
 *   STORAGE_SETS_BAD  read, and absent or broken: reason says why; a fact
 *                     about this image, not retried until it is replaced;
 *   STORAGE_SETS_NONE nothing kept for this image (never read: pending). */
enum { STORAGE_SETS_NONE = 0, STORAGE_SETS_OK = 1, STORAGE_SETS_BAD = 2 };
#define STORAGE_SETS_REASON 64
/* True when the list is kept as given (written, or already the same).
 * False: nothing changed; a kept list stays until the new one is written whole. */
bool storage_sets_put(int id, int state, const char *reason, const uint8_t *text);
int storage_sets_get(int id, uint8_t *text, char *reason, size_t rn); /* text or reason may be NULL */
uint32_t storage_sets_gen(void); /* bumped by every change of a kept list */

/* The shell core id (hardware id, e.g. 0x03 Atari 2600) a stored core
 * reported when it last ran, kept in NVS with the core image's CRC so a core
 * replaced in that slot does not inherit it. -1 when unknown. Save-state
 * files record the hardware id; this maps it back to a stored core. */
void storage_hwid_note(int id, int hwid);
int storage_hwid(int id);
/* The hardware id to note after a launch: only when the core loaded, the
 * file launched and the shell gave this launch's id; else -1 (note nothing:
 * a failed load would otherwise pin the previous game's id on this slot). */
static inline int storage_hwid_from_launch(bool loaded, bool launched, int hwid)
{
    return loaded && launched && hwid >= 0 && hwid <= 255 ? hwid : -1;
}

/* Store raw (uncompressed) data as a core, chunk by chunk (flash backup). */
typedef int (*core_source_fn)(uint8_t *buf, size_t len, void *ctx); /* fill buf, 0 = ok */
int storage_store_raw(int id, const char *name, uint32_t len, core_source_fn src, void *ctx,
                      char *err, size_t errlen);

bool storage_verify_menu(uint32_t crc,uint32_t uc);
