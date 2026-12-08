#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Pad layouts kept in NVS (docs/USB.md, "Controllers screen"): the default
 * for a pad model and interface (key mVVVVPPPPI, as before), and optionally
 * one per core (mVVVVPPPPICC, CC the shell core id: 0x02 NES, 0x03 Atari,
 * 0x04 CoCo 2...), so a layout follows a core across updates and slot moves.
 * Neither: the automatic layout from the pad's descriptor. */

enum { PADLAYOUT_AUTO, PADLAYOUT_DEFAULT, PADLAYOUT_CORE };
#define PADLAYOUT_MENU_CORE 0x01 /* the menu core always uses the default */

/* NVS key; core < 0: the default's */
void padlayout_key(char k[16], uint16_t vid, uint16_t pid, int iface, int core);

/* The layout for a pad when 'core' (shell core id, -1 unknown) is running:
 * its own if it has one (not for the menu core), else the default, else
 * none. Fills map64 for CORE and DEFAULT. */
int padlayout_load(uint16_t vid, uint16_t pid, int iface, int core, uint8_t map64[64]);

/* Does 'core' have its own layout for this pad? */
bool padlayout_core_has(uint16_t vid, uint16_t pid, int iface, int core);

/* Save a layout (core < 0: the default); true only when it is stored. */
bool padlayout_save(uint16_t vid, uint16_t pid, int iface, int core, const uint8_t map64[64]);

/* Delete a layout (core < 0: the default); true when it is gone
 * (also when there was none). */
bool padlayout_erase(uint16_t vid, uint16_t pid, int iface, int core);
