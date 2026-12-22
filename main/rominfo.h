#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ROM info and box art (docs/ROMINFO.md). Next to the ROMs, in an INFO folder:
 *   INFO/INDEX.TXT   one line per ROM, tab separated:
 *                    file, crc, name, year, publisher, developer, genre, players, art (1/0)[, match]
 *   INFO/<rom>.ART   box art for <rom>.<ext>: sector 0 header ("TLART", v2,
 *                    width, height, 64-colour palette), then one palette index
 *                    per pixel, rows of 224 bytes (the menu core's layout),
 *                    shown at 1x.
 *   INFO/<rom>.THM   a small PNG of it for the web page (the menu ignores it).
 * The web page writes them (auto-fill from the No-Intro checksum and libretro's
 * art and data, or by hand); the menu shows the clean names and the art. */

typedef struct {
    char file[96]; /* ROM file name in the folder */
    char name[96];
    char year[8];
    char publisher[48];
    char developer[48];
    char genre[40];
    uint8_t players;
    bool art;
} rom_info_t;

#define ART_MAX_W 224 /* the menu core's row stride */
#define ART_MAX_H 292 /* 64K pixels; the menu keeps the rows under it for the info text */

/* Reads <dir>/INFO/INDEX.TXT (one card session). Returns the entry count, or
 * -1 when the folder has none (or it cannot be read). */
int rominfo_load(const char *dir, rom_info_t *out, int max, char *msg, size_t n);

/* One card session: <dir>/INFO/<rom without extension>.ART into the menu
 * core (pixels and palette), then its registers: centred in the panel
 * [px, px + pw) at y = py, shown. *w and *h get its size. */
bool rominfo_art_to_core(const char *dir, const char *rom, int px, int py, int pw, int *w, int *h, char *msg,
                         size_t n);
/* Box art off (inside an ops session, menu core). */
void rominfo_art_off(void);

/* For the web page (each one card session). Writes go only into a folder
 * named INFO (made if missing), through a temporary file. */
bool rominfo_file_read(const char *path, bool (*out)(void *ctx, const uint8_t *d, size_t len), void *ctx, char *msg,
                       size_t n);
bool rominfo_file_write(const char *path, const uint8_t *data, size_t len, bool staged_art, char *msg, size_t n);
/* Upload a ROM: path = N:/ROMS/<DIR>/<NAME> (8.3 names; DIR is created).
 * Never replaces a file. The len bytes come from recv (returns bytes read,
 * <= 0 on error) and go to <DIR>/UPLOAD.TMP, renamed to NAME when complete,
 * so a broken transfer leaves no partial ROM. */
bool rominfo_rom_upload(const char *path, size_t len, int (*recv)(void *ctx, uint8_t *buf, size_t n), void *ctx,
                        char *msg, size_t n);
/* CRC-32 of the whole file and without a 16-byte iNES header (= whole if none). */
bool rominfo_crc(const char *path, uint32_t *size, uint32_t *crc, uint32_t *crc_nohdr, char *msg, size_t n);

/* Bumped on writes and deletes, except staged INFO art awaiting an index write. */
uint32_t rominfo_gen(void);
/* Bumped by every write or delete under N:/THEMES (the menu reloads its pictures). */
uint32_t rominfo_theme_gen(void);
/* Delete one file where the web page may write: <...>/INFO/<name>,
 * N:/THEMES/<theme>/<name> or N:/ROMS/<folder>/<name>; never a folder. */
bool rominfo_file_delete(const char *path, char *msg, size_t n);

/* Folders on the card holding files a stored core opens (by file type),
 * "dir\n" each; walked once and kept (until refresh, a ROM
 * upload or a change of the cores' file types). Returns the count, -1 on error. */
int rominfo_folders(const char **out, bool refresh, char *msg, size_t n);
void rominfo_folders_drop(void);

/* The game library (library.h, docs/LIBRARY.md): walks N:/ROMS on both
 * partitions in one card session. Returns the game count, -1 on error. */
struct library_s;
int rominfo_library_build(struct library_s *l, char *msg, size_t n);
bool dos_prepare(const char *path,const char *args,char *msg,size_t n);
bool dos_installed(void);
int dos_binary(const char *path);
