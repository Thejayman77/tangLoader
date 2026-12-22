#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* On-screen menu (menu core, fabric/menu). See menu.c. */
/* LEFT/RIGHT change a value on the selected line (Volume); elsewhere they act
 * as BACK/SELECT. */
/* NEXT (board button S1) is Down everywhere but the save-state browser's grid,
 * where it steps one save (Down moves a row). */
enum { MENU_KEY_UP = 1, MENU_KEY_DOWN, MENU_KEY_SELECT, MENU_KEY_BACK, MENU_KEY_LEFT, MENU_KEY_RIGHT, MENU_KEY_NEXT };

void menu_import_pulse(void);
void menu_init(void);            /* starts the background poll task */
void menu_key(int key);          /* queue a key (web, console) */
void menu_set_enabled(bool on);  /* stop/start polling the running core */
bool menu_enabled(void);
bool menu_active(void);          /* the menu core was seen on the last poll */
void menu_set_fine(bool fine);   /* 1x text 128x37 (saved in NVS) or 2x 64x18 */
bool menu_fine(void);
int menu_screen_text(char *out, size_t n); /* current screen as text lines */
int menu_selected(char *name, size_t n); /* highlighted index and its name */
void menu_window_reset(void);
void menu_ui_times(char *out, size_t n); /* UI timing counters, JSON */
void menu_return_times(char *out, size_t n); /* last completed OSD exit, JSON */
void menu_timing(char *out, size_t n); /* average poll timing since the last call */
const char *menu_last_rom(void); /* last launched game file ("" if none) */
/* Save or load a state of the running game for the web page: the menu task
 * pauses the game, does it and lets it go (waits for the result). */
bool menu_screenshot(uint8_t **image, size_t *size, char *msg, size_t n);
bool menu_state_op(bool save, int slot, char *msg, size_t n);
/* Start rom in stored core id and load its save state 'slot' (0 auto), as
 * the TV's save-state browser does; a running game's battery save is
 * written first. Waits for the menu task (up to 30 s). */
bool menu_play(int id, const char *rom, int slot, char *msg, size_t n);
bool menu_game_running(void); /* a game core (not the menu) answered on the last poll */
/* an Arcade core's set list could not be read; tried again after Refresh library */
bool menu_arcade_failed(int id);
uint32_t menu_discovery_gen(void); /* in-memory discovery status for the web catalog */

/* the last box-art load (ROM list), for the web page */
void menu_art_last(char *out, size_t n);
void menu_bg_dim(int d); /* console 'bg dim N' */
void menu_bg_preview(const char *path); /* console 'bg preview FILE': that picture alone until a key */
