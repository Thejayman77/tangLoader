/* Host test of main/library.c (the game library's rules, docs/LIBRARY.md).
 *   cc -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -I tools/stubs -I main \
 *      tools/library_test.c main/library.c -o /tmp/library_test && /tmp/library_test
 */
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "library.h"

static int s_bad, s_checks;
#define CHECK(c, ...)                                  \
    do {                                               \
        s_checks++;                                    \
        if (!(c)) {                                    \
            s_bad++;                                   \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                       \
            printf("\n");                              \
        }                                              \
    } while (0)

static bool ext_is(void *ctx, const char *file)
{
    const char *dot = strrchr(file, '.');
    return dot && !strcasecmp(dot + 1, ctx);
}

int main(void)
{
    /* skip rules */
    CHECK(lib_skip(".DS_Store", false, false), "dot file");
    CHECK(lib_skip("_old.nes", false, false), "underscore file");
    CHECK(lib_skip("_HACKS", true, false), "underscore folder");
    CHECK(lib_skip("Zelda.nes", false, true), "hidden attribute");
    CHECK(lib_skip("INFO", true, false) && lib_skip("states", true, false) && lib_skip("Saves", true, false) &&
              lib_skip("OPTS", true, false), "reserved folders, any case");
    CHECK(!lib_skip("INFO.nes", false, false), "a file named like a reserved folder is fine");
    CHECK(!lib_skip("NES", true, false) && !lib_skip("Zelda.nes", false, false), "plain names kept");
    CHECK(lib_skip("", false, false), "empty name");

    library_t l = {0};
    CHECK(lib_alloc(&l), "alloc");
    lib_clear(&l);
    int a = lib_add_dir(&l, "0:/ROMS/NES"), b = lib_add_dir(&l, "0:/ROMS/NES/Hacks"), c = lib_add_dir(&l, "1:/ROMS/A2600");
    CHECK(a == 0 && b == 1 && c == 2, "dir indices %d %d %d", a, b, c);
    rom_info_t ri = {0};
    snprintf(ri.name, sizeof ri.name, "The Legend of Zelda");
    snprintf(ri.year, sizeof ri.year, "1987");
    ri.art = true;
    CHECK(lib_add_game(&l, a, "ZELDA.NES", &ri), "add with info");
    CHECK(lib_add_game(&l, a, "METROID.NES", NULL), "add without info");
    snprintf(ri.name, sizeof ri.name, "Metroid");
    ri.art = false;
    CHECK(lib_add_game(&l, b, "METROID.NES", &ri), "same file name, other folder");
    CHECK(lib_add_game(&l, a, "1942.nes", NULL), "digits");
    CHECK(lib_add_game(&l, c, "ADVENT.A26", NULL), "other system");
    CHECK(lib_add_game(&l, a, "NOEXT", NULL), "no extension");
    CHECK(!lib_add_game(&l, 7, "X.NES", NULL), "bad folder index refused");
    CHECK(!strcmp(l.g[0].ri.file, "ZELDA.NES") && !strcmp(l.g[0].ri.name, "The Legend of Zelda") && l.g[0].ri.art &&
              !strcmp(l.g[0].ri.year, "1987"), "info kept, file set");
    CHECK(!strcmp(l.g[1].ri.name, "METROID"), "title from the file name: %s", l.g[1].ri.name);
    CHECK(!strcmp(l.g[5].ri.name, "NOEXT"), "title without extension: %s", l.g[5].ri.name);

    int v[16];
    int n = lib_view(&l, ext_is, "nes", v, 16);
    CHECK(n == 4, "nes view %d", n);
    /* sorted by title, then folder: 1942, METROID (0:/ROMS/NES), Metroid (.../Hacks), Zelda */
    CHECK(n == 4 && !strcmp(l.g[v[0]].ri.name, "1942") && v[1] == 1 && v[2] == 2 &&
              !strcmp(l.g[v[3]].ri.name, "The Legend of Zelda"), "order %d %d %d %d", v[0], v[1], v[2], v[3]);
    CHECK(!lib_view_dup(&l, v, n, 0) && lib_view_dup(&l, v, n, 1) && lib_view_dup(&l, v, n, 2) && !lib_view_dup(&l, v, n, 3),
          "duplicate titles flagged (case-insensitive)");
    CHECK(!strcmp(lib_dir_short(&l, v[2]), "Hacks") && !strcmp(lib_dir_short(&l, v[1]), "NES"), "short folder");
    char p[300];
    lib_path(&l, v[2], p, sizeof p);
    CHECK(!strcmp(p, "0:/ROMS/NES/Hacks/METROID.NES"), "path %s", p);
    CHECK(lib_find(&l, "0:/ROMS/NES/Hacks", "metroid.nes") == 2 && lib_find(&l, "0:/ROMS/NES", "METROID.NES") == 1,
          "find by folder and file");
    CHECK(lib_find(&l, "0:/ROMS", "METROID.NES") == -1, "find needs the folder");
    n = lib_view(&l, ext_is, "a26", v, 16);
    CHECK(n == 1 && !strcmp(l.g[v[0]].ri.file, "ADVENT.A26"), "a26 view");
    n = lib_view(&l, ext_is, "nes", v, 2);
    CHECK(n == 2, "view capped at max: %d", n);
    n = lib_view(&l, ext_is, "ccc", v, 16);
    CHECK(n == 0, "empty view");

    /* limits */
    lib_clear(&l);
    CHECK(l.n == 0 && !l.full, "clear");
    char big[LIB_DIR_LEN + 10];
    memset(big, 'x', sizeof big - 1), big[sizeof big - 1] = 0;
    CHECK(lib_add_dir(&l, big) == -1 && l.full, "folder name too long");
    lib_clear(&l);
    for (int i = 0; i < LIB_DIRS_MAX; i++) {
        char d[32];
        snprintf(d, sizeof d, "0:/ROMS/D%d", i);
        lib_add_dir(&l, d);
    }
    CHECK(l.ndirs == LIB_DIRS_MAX && !l.full && lib_add_dir(&l, "0:/ROMS/ONE") == -1 && l.full, "folder limit");
    lib_clear(&l);
    lib_add_dir(&l, "0:/ROMS/X");
    char longf[120];
    memset(longf, 'y', sizeof longf - 1), longf[sizeof longf - 1] = 0;
    CHECK(!lib_add_game(&l, 0, longf, NULL) && l.full && l.n == 0, "file name too long");
    lib_clear(&l);
    lib_add_dir(&l, "0:/ROMS/X");
    int added = 0;
    for (int i = 0; i < LIB_GAMES_MAX + 5; i++) {
        char f[32];
        snprintf(f, sizeof f, "G%05d.NES", i);
        added += lib_add_game(&l, 0, f, NULL);
    }
    CHECK(added == LIB_GAMES_MAX && l.full, "game limit %d", added);

    printf("%d checks, %d wrong\n%s\n", s_checks, s_bad, s_bad ? "FAIL" : "PASS");
    return s_bad != 0;
}
