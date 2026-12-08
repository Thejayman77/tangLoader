#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Battery saves (docs/SAVES.md). The core mirrors the game's save RAM
 * (fabric/save, core registers 0x8000+ / 0xA00); the S3 restores it at launch
 * and writes it to <rom dir>/SAVES/<rom name>.SAV when it changes. */

#define SAVE_SIZE 8192   /* the page the core mirrors (SDRAM 0x3C0000) */
#define SAVE_MAX 32768   /* the largest battery RAM (MMC5 EWROM) */

/* Boards whose battery RAM is not simply the 8 KB at $6000 (cardfs.c detects them) */
enum {
    SAVE_PLAIN, /* 8 KB, mirrored */
    SAVE_SOROM, /* MMC1 SOROM: 16 KB RAM, the battery half is the mirrored page; the other is at 0x3C2000 */
    SAVE_32K,   /* MMC5 EWROM: 32 KB, all battery; 0x3C2000-0x3C7FFF read through the save-state engine
                 * (the game holds meanwhile), so saved on Exit / Reset only, no auto-save */
};

/* rom "0:/ROMS/NES/ZELDA.NES" -> dir "0:/ROMS/NES/SAVES", file ".../SAVES/ZELDA.SAV" */
void save_paths(const char *rom, char *dir, size_t dn, char *file, size_t fn);

/* From card_launch (inside its session): the game started with this save RAM
 * (battery = false: the game has none, or the core cannot mirror it). data
 * holds save_bytes(board) bytes. */
void save_launch(const char *rom, bool battery, int board, const uint8_t *data);
/* From an arcade launch (inside its session): the core mirrors an n-byte save
 * (n < 1 KB: an EAROM, 0xA03/0xA04; tangCade digdug/docs/DESIGN.md "On the
 * card"); data is what the card's file held (or the core's blank). Written
 * 3 s after the game last changed it, with no once-a-minute limit. */
void save_launch_arcade(const char *rom, const uint8_t *data, int n);
/* Before another core replaces the game (web page, console): save first, as
 * Exit does. Takes its own session. */
void save_before_replace(void);
/* The running game has an arcade save (the in-game menu offers Clear high scores). */
bool save_is_arcade(void);
/* The last write to the card failed and none has succeeded since: the in-game
 * menu says so ("High scores not saved") until one does. */
bool save_unsaved(void);
/* Clear high scores, after the game was launched again with its chip blanked
 * (card_arcade_clear_next): the blank file is written now. Outside a session. */
void save_clear(void);
int save_board(void);        /* the running game's board (SAVE_PLAIN when none) */
int save_bytes(int board);   /* its battery RAM size */

/* Inside an ops session while the game runs (menu poll): true when a write is
 * due; then call save_flush() after the session. Auto-save: 3 s after the game
 * last wrote its save RAM, at most once a minute, only if the contents changed. */
bool save_poll(void);
/* Inside an ops session before leaving the game (exit / reset): true when the
 * save RAM differs from the file. paused: the game is paused right now (a 32 KB
 * board is read with the game paused for a moment and then let go again). */
bool save_final(bool paused);
/* Outside a session: write the due save to the card (needs the game core's shell). */
void save_flush(void);

void save_request(void); /* console: check and save on the next poll */
/* console: read the first 8 KB through the save-state engine (the 32 KB path,
 * game held a moment) and compare it with the mirror */
bool save_check_sdram(char *msg, size_t n);
void save_status(char *out, size_t n);
