#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Each call erases the FPGA's SRAM to reach the SPI flash, and reloads the
 * FPGA from flash when done. Requires a clear JTAG bus (caller probes). */
bool spiflash_id(void);
bool spiflash_verify(int id);                   /* read-only compare with a stored core */
bool spiflash_write(int id, bool allow_tail);   /* erase + program + verify at flash 0 */
int spiflash_backup(int id, uint32_t len);      /* copy flash[0..len) to a core (id<0: free id); returns id */
/* after a write/verify/id/backup: did the FPGA boot from the flash afterwards (DONE)? */
bool spiflash_booted(void);
