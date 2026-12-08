#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A core's own in-game menu options (docs/CORE_PROTOCOL.md, "Core options";
 * fabric/coreopt/tl_coreopt.v). The core describes them in registers
 * 0xE00-0xEBF ("TO1\n" or "TO2\n", then "Label=V0,V1,...\n" lines); 0xEC0+i
 * holds option i's value index. The S3 shows them in the in-game menu and
 * sets them at every launch before the core is released. Choices are kept
 * per core id in NVS (dropped when the core's descriptor changes), except
 * per-game options (TO2, a line starting with '~'): those are kept per core
 * and ROM in a file beside the ROM (<rom dir>/OPTS/NAME.Cnn, cardfs.c), and
 * a game without one starts on value 0 (Auto). */

#define COREOPT_MAX 16
#define COREOPT_VALS 16
#define COREOPT_LABEL 18 /* incl. NUL: 17 characters fit the in-game menu */
#define COREOPT_VAL 8   /* incl. NUL: 7 characters */

typedef struct {
    char label[COREOPT_LABEL];
    char val[COREOPT_VALS][COREOPT_VAL];
    int nval;
    int cur;
    bool game; /* per-game (TO2 '~'): value 0 is Auto */
} coreopt_t;

#define COREOPT_DESC_LEN 192

/* Parse a descriptor (leading NULs skipped). Returns the option count (0
 * for none), -1 when it is not "TO1" or "TO2". Option i is line i: parsing
 * stops at the first bad line (label 1-17 characters, 2-8 values of 1-7;
 * TO2: 2-16 values, and a leading '~' marks a per-game option), so later
 * options never shift onto another option's register. *hash: CRC-32 of the
 * text. Pure: host tested. */
int coreopt_parse(const uint8_t *d, size_t n, coreopt_t *out, int max, uint32_t *hash);
/* Per-game values from a file's text ("Label=Value" lines): each per-game
 * option gets its line's value, or 0 (Auto) when it has none or the value is
 * not one of its own. Other options and unknown lines are left alone. Pure. */
void coreopt_game_apply(coreopt_t *o, int n, const char *text);
/* The per-game options not on Auto as that text; returns its length (0:
 * all on Auto, the file can go). Pure. */
int coreopt_game_text(const coreopt_t *o, int n, char *out, size_t cap);
int coreopt_game_count(const coreopt_t *o, int n);

/* Inside an ops session, the core running. */
int coreopt_load(int core_id); /* read the running core's options and their current values; count (0 if unreadable) */
/* card_launch, core still held: load, then write every saved choice (NVS;
 * per-game ones from game_text, the ROM's options file, NULL = none) and
 * read them back. True when the core has no options or all were set; false
 * when it has options and they could not all be read or set (the launch then
 * stops, the core held). */
bool coreopt_launch(int core_id, const char *game_text);
/* The descriptor the last load read (COREOPT_DESC_LEN bytes), NULL if none:
 * the S3 keeps a copy per stored core for when the core is not running. */
const uint8_t *coreopt_desc(void);
void coreopt_forget(void); /* a new launch: nothing loaded, no descriptor */
int coreopt_count(void);
const coreopt_t *coreopt_get(int i);
typedef enum {
    COREOPT_FAILED,  /* the core did not take it (nothing changed) */
    COREOPT_APPLIED, /* the game has it, but it could not be saved for next time */
    COREOPT_SAVED,   /* the game has it and it is saved */
    COREOPT_GAME,    /* a per-game option: the core has it; the caller saves the ROM's file */
} coreopt_result_t;
coreopt_result_t coreopt_set(int i, int v); /* write it to the core (read back) and save it */
/* The loaded options' per-game text (coreopt_game_text over them). */
int coreopt_game_text_now(char *out, size_t cap);
int coreopt_core(void); /* the shell core id the loaded options are for, -1 none */
