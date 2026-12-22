#pragma once
#include <stdbool.h>
#include <stdint.h>

/* MCU side of the tangLoader shell (docs/SHELL.md). Call inside an ops
 * session (ops_session_begin/end): these functions drive JTAG directly. */

enum {
    SH_NOP = 0x00, SH_ID = 0x01, SH_STATUS = 0x02, SH_INFO_LO = 0x03, SH_INFO_HI = 0x04,
    SH_CLKINFO = 0x05, SH_FLAGS_CLR = 0x08, SH_SPI_CFG = 0x10, SH_SPI_XFER = 0x11, SH_SD_RDBLK = 0x12,
    SH_BUF_PTR = 0x13, SH_BUF_STREAM = 0x14, SH_ROM_ADDR = 0x20, SH_CORE_CTRL = 0x21,
    SH_CREG_ADDR = 0x22, SH_CREG_WR = 0x23, SH_CREG_RD = 0x24,
    SH_CREG_BLKRD = 0x15, SH_SD_WRBLK = 0x16, /* v4 */
};
#define SH_RESP_BUSY 0x1u
#define SH_RESP_ERR 0x2u
#define SH_RESP_MENU 0x4u
#define SH_ID_TL 0x544Cu /* "TL"; low byte of the ID data is the shell version */

/* core ids (docs/SHELL.md, "Core IDs"); STATUS data [23:16] */
#define CORE_ID_MENU 0x01
#define CORE_ID_NES 0x02
#define CORE_ID_A2600 0x03
#define CORE_ID_COCO2 0x04

void shell_reset_state(void);            /* after a TAP reset (IR unknown) */
uint32_t shell_scan(uint32_t word);      /* one ER1 scan: returns the capture */
/* Run one command and wait until not busy. Returns false on error/timeout;
 * *resp (may be NULL) gets the final response word. */
bool shell_cmd(uint8_t op, uint32_t arg, uint32_t *resp);
bool shell_present(uint32_t *id);        /* ID op answers "TL", any version */
int shell_version(void);                 /* from the last shell_present */
uint32_t shell_clk_khz(void);            /* CLKINFO (v2), 108000 for v1 */
bool shell_buf_write(uint16_t ptr, const uint8_t *src, int n); /* verified by read-back */
void shell_force_tck_ns(uint32_t ns); /* 0 = automatic (from CLKINFO) */
void shell_write_errors(uint32_t *bad, uint32_t *fixed);         /* mismatches seen / recovered */
/* Copy n (1..512) buffer bytes into the core's stream port at addr (v2). */
bool shell_stream_to_core(uint32_t addr, const uint8_t *src, int n);
bool shell_buf_read(uint16_t ptr, uint8_t *dst, int n);

/* Core register port (shell v3): byte registers, address auto-increments. */
bool shell_creg_write(uint16_t addr, const uint8_t *src, int n);
bool shell_creg_read(uint16_t addr, uint8_t *dst, int n);
bool shell_creg_w8(uint16_t addr, uint8_t v);
int shell_creg_r8(uint16_t addr);  /* -1 on error */
/* Many core registers at once (v4: CREG_BLKRD through the buffer, 512 per step). */
bool shell_creg_block_read(uint16_t addr, uint8_t *dst, int n);

/* Accelerated paths when the JTAG transport offers them (jtag_accel(); the
 * USB/BL616 transport). Same results and session-fault rules as the
 * shell_cmd() sequences they replace. */
bool shell_sd_accel(void);
int shell_sd_cmd(uint8_t cmd, uint32_t arg, uint8_t crc); /* R1 or -1 */
/* CMD17 at card_addr, SD_RDBLK, 512 bytes from the shell buffer */
bool shell_sd_read_block(uint32_t card_addr, uint8_t *buf512, int *r1, uint32_t *rdblk_resp);
/* op/arg up to count times; returns how many succeeded */
int shell_cmd_repeat(uint8_t op, uint32_t arg, int count, uint32_t *resp);

bool shell_stream_usb55(uint32_t addr,const uint8_t *src,int n);
