#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rominfo.h"

/* The game library (docs/LIBRARY.md): every game file under N:/ROMS on the
 * card, with its clean name from the folder's INFO/INDEX.TXT. The loader's
 * home screen lists a stored core's games from it. This file is the
 * hardware-free part (host-tested, tools/library_test.c); the card walk is
 * rominfo_library_build (rominfo.c). */

#define LIB_GAMES_MAX 4000
#define LIB_DIRS_MAX 256
#define LIB_DIR_LEN 200
#define LIB_DEPTH_MAX 4 /* N:/ROMS/a/b/c/d */

typedef struct {
    rom_info_t ri; /* ri.file = the file name in its folder; ri.name = its title (never empty) */
    uint16_t dir;  /* index into dirs */
} lib_game_t;

typedef struct library_s {
    lib_game_t *g;
    int n;
    char (*dirs)[LIB_DIR_LEN];
    int ndirs;
    bool full; /* games or folders were left out (limits) */
} library_t;

/* The scanning rules: names starting with '.' or '_', FAT hidden or system
 * entries, and the folders INFO, STATES, SAVES and OPTS are never part of
 * the library. (Folders a core's system-ROM descriptor names are left out
 * too: rominfo.c asks sysrom_hidden_dir.) */
bool lib_skip(const char *name, bool dir, bool hidden);

bool lib_alloc(library_t *l); /* the arrays (PSRAM on the board); false: no memory */
void lib_clear(library_t *l);
/* A folder (full path, no trailing '/'); its index, or -1 when full. */
int lib_add_dir(library_t *l, const char *path);
/* A game in folder d; ri may be NULL (no INDEX entry). The title falls
 * back to the file name without its extension. */
bool lib_add_game(library_t *l, int d, const char *file, const rom_info_t *ri);

/* The games a core opens: indices into l->g, sorted by title (then folder,
 * then file), at most max. claims(file) says whether the core opens it. */
int lib_view(const library_t *l, bool (*claims)(void *ctx, const char *file), void *ctx, int *out, int max);
/* View entry k shares its title with another entry of the view (show the folder). */
bool lib_view_dup(const library_t *l, const int *v, int n, int k);
/* The game at dir/file, -1 none. */
int lib_find(const library_t *l, const char *dir, const char *file);
/* Full path of game i into out. */
void lib_path(const library_t *l, int i, char *out, size_t n);
/* The folder's last part ("0:/ROMS/NES/Hacks" -> "Hacks"). */
const char *lib_dir_short(const library_t *l, int i);
