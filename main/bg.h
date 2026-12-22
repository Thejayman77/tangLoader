#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Background pictures for the menu core's home screen (fabric/menu/tl_gfx.v).
 *
 * A background is a .TLB file on the card: a 512-byte header ("TLBG",
 * version 1, width 1024, height 600), a 1024-byte palette (256 entries of
 * R, G, B, unused), then 1024 x 600 bytes of palette indices
 * (tools/mkbg.py makes them). The core's shell streams it from the card
 * straight into the menu core's SDRAM (the S3 never handles the pixels),
 * a chunk of sectors at a time so the menu keeps answering keys. Several
 * pictures stay there (BG_SLOTS), so going back to one is a register
 * write. The SDRAM is not trusted across an FPGA reload (ops_generation):
 * everything is loaded again after a game. */

#define BG_SLOTS 8 /* GFX_BG_N */
#define BG_DIR "0:/THEMES/DEFAULT"

enum { BG_MORE, BG_DONE, BG_MISSING, BG_ERROR };

/* The background file for a system name (characters FAT refuses become '_'). */
void bg_path(const char *sys, char *out, size_t n);

/* The slot holding path, loaded under this FPGA configuration; -1 none. */
int bg_slot(const char *path);
/* path is known to have no usable file (until bg_forget or an FPGA reload). */
bool bg_missing(const char *path);
/* Forget missing files and loaded slots (Refresh library: files may have changed). */
void bg_forget(void);

/* One step of loading path: at most 'sectors' card sectors streamed, in one
 * card session of its own (the caller holds no session). A different path
 * than the one in progress abandons that one. Never loads into the slot
 * 'keep' (the one on screen). BG_DONE when it is all in (bg_slot finds it). */
int bg_step(const char *path, int sectors, int keep, char *msg, size_t n);
/* path is being loaded (a step has started it and it is not done). */
bool bg_loading(const char *path);

/* Inside a shell session with the menu core: show slot (-1: no picture),
 * with color-8 cells at darkness dim (tl_gfx.v). Takes effect at the next
 * frame. */
#define BG_LOADING (-3) /* subtle gradient on new menu cores, plain on older ones */
bool bg_show(int slot, int dim);

/* Console: the slots and the last load's timing. */
void bg_status(char *out, size_t n);

/* ---- each home-screen entry's logo and title (gfx.h slots GFX_LOGO and
 * GFX_TITLE): <BG_DIR>/<entry> logo.TLB (at most 192 x 140) and
 * <entry> title.TLB (at most 784 x 48), color 0 see-through. Either may be
 * missing (the menu then draws the name as text). */
typedef struct {
    int row, w, h; /* in the SDRAM */
    bool ok;
} bg_img_t;
/* The cache entry holding name's pictures under this FPGA configuration
 * (loaded or found missing), -1 none. */
int bg_ent(const char *name);
/* One card session: both pictures of name (the caller holds no session);
 * never into cache entry keep. Returns its cache entry, -1 when the card
 * could not be used. */
int bg_ent_load(const char *name, int keep, char *msg, size_t n);
const bg_img_t *bg_logo(int e);
const bg_img_t *bg_title(int e);
