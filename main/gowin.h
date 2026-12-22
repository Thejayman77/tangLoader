#pragma once
#include <stdbool.h>
#include <stdint.h>


/* Gowin GW2A(R)-18(C) configuration over JTAG. Sequence follows
 * openFPGALoader src/gowin.cpp (programSRAM/eraseSRAM/writeSRAM/reset).
 * All functions expect jtag_attach() to have been called. */

#define GW_STATUS_CRC_ERROR    (1u << 0)
#define GW_STATUS_BAD_COMMAND  (1u << 1)
#define GW_STATUS_ID_FAIL      (1u << 2)
#define GW_STATUS_TIMEOUT      (1u << 3)
#define GW_STATUS_MEMORY_ERASE (1u << 5)
#define GW_STATUS_EDIT_MODE    (1u << 7)
#define GW_STATUS_DONE_FINAL   (1u << 13)
#define GW_STATUS_READY        (1u << 15)

#define GW2AR18_IDCODE 0x0000081Bu
uint32_t gw_idcode(void);
uint32_t gw_status(void);
uint32_t gw_usercode(void);
void gw_print_status(uint32_t s);
void gw_cmd(uint8_t c);        /* IR scan + 6 idle clocks */
bool gw_erase_sram(void);      /* FPGA unconfigured; MSPI pins released */
void gw_reload(void);
bool gw_wait_done(int ms);     /* poll status until DONE (e.g. after a reload) */ /* RELOAD + NOOP: FPGA reconfigures from its SPI flash */

/* Check the stored core, erase SRAM, stream it in, finish.
 * Returns true when DONE_FINAL is set and the usercode matches. */
bool gw_load_core(int id, bool usb);

