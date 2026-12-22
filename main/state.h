#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Save states (docs/STATES.md). The game core moves its whole state through
 * core registers 0xD00-0xD09 / 0x1000-0x41FF and the shell's byte stream
 * (tangLoaderNES jsj/tl_nes/tl_nes_ss.sv); the S3 keeps it on the card in
 * <rom dir>/STATES/<rom name>.S1 .. .S4, and .SA for the automatic state
 * written when leaving the game. The game must be paused (in-game menu). */

#define STATE_AUTO 0   /* slot 0: written on Exit to menu, offered at the next launch */
#define STATE_SLOTS 5  /* 0 auto, 1..4 */

typedef struct {
    bool used;
    int64_t time; /* unix seconds when saved, 0 if the clock was not set */
} state_slot_t;

/* Inside an ops session, game paused. */
int state_capabilities(bool *can_shoot);
/* Inside the current shell session. Caller frees the returned BMP. */
bool state_screenshot(bool paused, uint8_t **image, size_t *size, char *msg, size_t n);
/* Outside a session, from the OSD with the game paused. */
bool state_save_screenshot(const char *rom, char *msg, size_t n);
int state_support(void);     /* -1 the core has none, 0 not for this game (mapper), 1 yes */
bool state_grab_live(void);  /* keep the paused screen, to put back after previews */
bool state_put_live(void);   /* put it back (no-op if none kept) */
void state_drop_live(void);
/* Load state browsing holds the core's previews (format 3): the next slot's
 * picture replaces the game's frame, not the last picture, so the menu shows
 * black while it loads. */
bool state_previews_held(void);
/* Read SDRAM through the save-state engine (battery RAM above the mirrored 8 KB).
 * paused = false: the game is held for the read (about one frame) and let go. */
bool state_read_sdram(uint32_t addr, uint8_t *dst, int len, bool paused);

/* Outside a session: each is one card session (the game stays paused). */
bool state_scan(const char *rom, state_slot_t *slots, char *msg, size_t n);
bool state_save(const char *rom, int slot, char *msg, size_t n);
bool state_load(const char *rom, int slot, char *msg, size_t n);
bool state_preview(const char *rom, int slot, char *msg, size_t n); /* show the slot's screen */

/* The slot's file, in chunks, for the web page (one card session). Nothing
 * is passed to out when the file cannot be opened (false, msg says why). */
bool state_file_read(const char *rom, int slot, bool (*out)(void *ctx, const uint8_t *d, size_t len), void *ctx,
                     char *msg, size_t n);
void state_file_name(const char *rom, int slot, char *out, size_t n); /* "Metroid.S1" */
/* The ROM a slot's state was saved from ("<rom dir>/<file in its header>"). */
bool state_rom_path(const char *rom, int slot, char *out, size_t on, int *core, char *msg, size_t n);
/* (core: the core the state was made by, -1 unknown; format 2 files are the NES's) */

/* Save-state browser (loader screen): every state file on the card. */
typedef struct {
    char rom[260];  /* the game (from the header, filled when its page is shown), "" until then */
    char file[260]; /* the state file */
    int slot;       /* 0 auto, 1..4 */
    int core;       /* the core the state was made by (shell core id), -1 until its page is shown */
    int64_t time;
} state_entry_t;
/* The STATES folders known to hold states (the S3 remembers them; the first
 * time both partitions are walked, folders up to 4 deep). Directory entries
 * only, newest first by file time. Returns the count, -1 on error. */
int state_find_all(state_entry_t *out, int max, char *msg, size_t n);
/* One card session: the file's preview into the menu core's SDRAM and shown
 * in its preview slot at (x, y), 256 pixels wide (gfx.h; an NES picture in
 * the NES's colors, a format-3 one in its own). *ok false when it has none
 * (the slot stays off). Reads the header too: fills rom, core (and the exact
 * time). False only when the card could not be used. */
bool state_preview_to_core(state_entry_t *e, int x, int y, bool *ok, char *msg, size_t n);

/* The save-state index (the browser on the TV and the web page): one entry
 * per game with saves, keyed by the core that made them and the ROM's full
 * path (two games of the same name in different folders stay apart). Built
 * from the STATES folders the S3 knows, kept until a save or a refresh. */
typedef struct {
    int core;        /* the hardware core (shell core id) that made them; format 2 files: the NES */
    char dir[200];   /* the ROM folder ("0:/ROMS/A2600") */
    char stem[96];   /* the state files' name: <dir>/STATES/<stem>.S1 .. .SA */
    char rom[96];    /* the ROM file in dir, from a state's header ("" if unread) */
    char title[96];  /* its clean name from <dir>/INFO/INDEX.TXT, else the file name */
    uint8_t used;    /* bit s: slot s has a state (0 Auto, 1-4) */
    int64_t t[5];    /* their file times */
    int64_t newest;
} state_game_t;
/* The index (one or more card sessions while building). refresh: build it
 * again. Returns the count (*g points at the entries), -1 on error. */
/* every game with save states, copied into *buf (grown as needed, PSRAM);
 * kept between calls, rebuilt after a save or with refresh; -1 on error */
int state_index_copy(state_game_t **buf, int *cap, bool refresh, char *msg, size_t n);
void state_index_drop(void); /* a state was written: the next get rebuilds */
/* A hardware core's name for people: the stored core known to be it
 * ("tangLoader " left off), else "Core 0xNN". */
void state_core_name(int core, char *out, size_t n);

/* "5 min ago", "yesterday", "Nov 24" ... (or "" when unknown) */
void state_age(int64_t t, char *out, size_t n);

bool state_compare(const char *rom, int a, int b, char *msg, size_t n); /* console check */
