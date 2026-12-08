#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "ff.h"

/* Save files on the card, replaced so that an interruption at any point (a
 * failed call, a power cut) leaves either the old file or the new one, never
 * neither (docs/SAVES.md "How"). For NAME.SAV the helpers use NAME.TMP (the
 * new contents being written) and NAME.BAK (the old file while it is
 * replaced). The card is mounted by the caller. */

/* NAME.SAV -> NAME.TMP and NAME.BAK */
void savefile_paths(const char *file, char *tmp, char *bak, int n);

/* Write data as the new NAME.SAV: NAME.TMP written and closed; the old
 * NAME.SAV renamed to NAME.BAK; NAME.TMP renamed to NAME.SAV; NAME.BAK
 * deleted. A failure before the second rename leaves the old NAME.SAV; a
 * failed second rename puts NAME.BAK back. Runs savefile_recover first. */
FRESULT savefile_replace(const char *file, const uint8_t *data, UINT len);

/* Which file holds the save, for reading (the card may be write-protected
 * then, so nothing is changed): NAME.SAV if there is one (complete: it is
 * only ever made by a rename), else NAME.BAK (a replace stopped between its
 * renames: the old save). false: neither (no save yet). */
bool savefile_source(const char *file, char *path, int n);

/* What an interrupted replace left, put right (before a save is read or
 * written): NAME.SAV and NAME.BAK both: NAME.SAV is the complete new file,
 * NAME.BAK goes; NAME.BAK alone: stopped between the renames, NAME.BAK
 * becomes NAME.SAV again (the old save); a NAME.TMP is never trusted (it may
 * be partly written) and goes. Returns true if anything was changed. */
bool savefile_recover(const char *file);
