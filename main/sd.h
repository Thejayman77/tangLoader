#pragma once
#include <stdbool.h>
#include <stdint.h>

/* SD card in SPI mode through the shell's byte/block engine. Writes need
 * shell v4 (SD_WRBLK).
 * Call inside an ops session with the shell present. */

typedef struct {
    bool v2, ccs;       /* SD v2 card; block addressing (SDHC/SDXC) */
    uint32_t ocr;
    uint32_t sectors;   /* from the CSD, 0 if unknown */
} sd_info_t;

void sd_set_fast_div(int div);           /* SPI divider after init (default 2 = 18 MHz) */
int sd_get_fast_div(void);
bool sd_init(sd_info_t *info);
/* Is the card sd_init set up still there? CMD13 (SEND_STATUS): 1 yes,
 * 0 gone or replaced (no answer, or an uninitialized card), -1 the shell
 * transfer failed (cannot tell). */
int sd_check(void);
bool sd_read(uint32_t lba, uint8_t *buf512);
/* Write one block and read it back (3 attempts). Shell v4. */
bool sd_write(uint32_t lba, const uint8_t *buf512);
/* Stream count blocks from lba into the core's ROM port at rom_addr. */
bool sd_stream(uint32_t lba, uint32_t count, uint32_t rom_addr);
bool sd_write_buf(uint32_t lba); /* the shell buffer -> block (v4), no read-back */

/* NULL on success. The diagnostic never includes the card serial number. */
const char *sd_identity_error(uint8_t cid[16]);
bool sd_extent_identity(uint8_t cid[16]);
bool sd_extent_fresh(uint32_t lba, uint8_t *buf);
bool sd_native_read(uint32_t lba,uint8_t *buf);
/* Local reinstall only, after verified stream and durable pending record. */
bool sd_clear_linux_superblock(uint32_t base,uint32_t count,const uint8_t cid[16]);
