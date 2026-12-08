/* Save files replaced safely: see savefile.h. */
#include "savefile.h"

#include <stdio.h>
#include <string.h>

void savefile_paths(const char *file, char *tmp, char *bak, int n)
{
    int l = (int)strlen(file);
    const char *dot = strrchr(file, '.');
    const char *sl = strrchr(file, '/');
    int stem = dot && (!sl || dot > sl) ? (int)(dot - file) : l;
    snprintf(tmp, n, "%.*s.TMP", stem, file);
    snprintf(bak, n, "%.*s.BAK", stem, file);
}

static bool exists(const char *p)
{
    static FILINFO fi;
    return f_stat(p, &fi) == FR_OK;
}

bool savefile_source(const char *file, char *path, int n)
{
    char tmp[300], bak[300];
    savefile_paths(file, tmp, bak, sizeof tmp);
    if (exists(file)) return snprintf(path, n, "%s", file), true;
    if (exists(bak)) {
        printf("save: %s missing, %s there (a write was interrupted): reading the old save\n", file, bak);
        return snprintf(path, n, "%s", bak), true;
    }
    return false;
}

/* the paths made once by the caller (each path buffer is 300 bytes of a task's stack) */
static bool recover(const char *file, const char *tmp, const char *bak)
{
    bool changed = false;
    bool sav = exists(file), old = exists(bak);
    if (old && sav) changed |= f_unlink(bak) == FR_OK;       /* the new file is complete */
    else if (old) changed |= f_rename(bak, file) == FR_OK;   /* stopped between the renames: the old save back */
    if (exists(tmp)) changed |= f_unlink(tmp) == FR_OK;      /* maybe partly written: never used */
    if (changed) printf("save: %s: an interrupted write was put right (old %s)\n", file, old ? sav ? "dropped, new kept" : "kept" : "none");
    return changed;
}

bool savefile_recover(const char *file)
{
    char tmp[300], bak[300];
    savefile_paths(file, tmp, bak, sizeof tmp);
    return recover(file, tmp, bak);
}

FRESULT savefile_replace(const char *file, const uint8_t *data, UINT len)
{
    char tmp[300], bak[300];
    savefile_paths(file, tmp, bak, sizeof tmp);
    recover(file, tmp, bak);
    static FIL f;
    UINT wr = 0;
    FRESULT r = f_open(&f, tmp, FA_CREATE_ALWAYS | FA_WRITE);
    if (r == FR_OK) {
        r = f_write(&f, data, len, &wr);
        FRESULT rc = f_close(&f);
        if (r == FR_OK) r = rc;
        if (r == FR_OK && wr != len) r = FR_DENIED;
    }
    if (r != FR_OK) {
        f_unlink(tmp); /* the old NAME.SAV is untouched */
        return r;
    }
    bool had = exists(file);
    if (had) {
        r = f_rename(file, bak);
        if (r != FR_OK) {
            f_unlink(tmp);
            return r; /* the old NAME.SAV is untouched */
        }
    }
    r = f_rename(tmp, file);
    if (r != FR_OK) {
        if (had) f_rename(bak, file); /* the old one back (or, if that fails too, the next recover does it) */
        f_unlink(tmp);
        return r;
    }
    if (had) f_unlink(bak); /* left over if it fails: the next recover drops it */
    return FR_OK;
}
