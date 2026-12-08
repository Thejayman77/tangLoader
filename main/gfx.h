#pragma once
#include <stdbool.h>
#include <stdint.h>

/* The menu core's pictures (fabric/menu/tl_gfx.v; docs/THEMES.md): images in
 * its 8 MB SDRAM, one SDRAM row (1024 bytes) per image line after a palette
 * row, shown by the background layer or the eight slots. The SDRAM map and
 * the slots each user owns are here. Every write needs a shell session with
 * the menu core. */

/* stream addresses */
#define GFX_RAW 0x800000u       /* + SDRAM byte */
#define GFX_WIN 0x700000u       /* + byte k of an image's lines (gfx_window) */
#define GFX_ROW_ADDR(r) (GFX_RAW + (uint32_t)(r) * 1024u)

/* slots (lower numbers in front; they never overlap) */
enum { GFX_LOGO, GFX_TITLE, GFX_ART, GFX_PREV, GFX_SLOTS = 8 };

/* SDRAM rows. Each region also holds the lines a last, partial sector may
 * add past an image (up to 511 bytes: ceil(512 / width) lines). */
#define GFX_BG_ROW0 16          /* backgrounds: GFX_BG_N x 608 rows (palette + 600 lines) */
#define GFX_BG_ROWS 608
#define GFX_BG_N 8
#define GFX_ART_ROW 4880        /* box art: 300 rows */
#define GFX_ART_ROWS 300
#define GFX_PREV_ROW 5184       /* the save-state preview: 256 rows */
#define GFX_PREV_ROWS 256
#define GFX_ENT_ROW0 5440       /* each home-screen entry's logo and title: GFX_ENT_N x 216 rows */
#define GFX_ENT_ROWS 216
#define GFX_ENT_N 12
#define GFX_LOGO_ROWS 160       /* the logo first, then the title */
#define GFX_TITLE_ROWS 56

/* The lines that follow (GFX_WIN + k) go to the image at row: line j of
 * 'stride' bytes into row + 1 + j. */
bool gfx_window(int row, int stride);
/* Show slot k: the image at row, src_w pixels wide and h lines, at screen
 * (x, y) (x rounded down to a multiple of 4) over dw pixels, step = src_w *
 * 256 / dw; key0: color 0 see-through. From the next frame. */
bool gfx_slot(int k, int row, int x, int y, int src_w, int dw, int h, bool key0);
bool gfx_slot_off(int k);
/* every slot off (the background is separate: bg_show) */
bool gfx_slots_off(void);
