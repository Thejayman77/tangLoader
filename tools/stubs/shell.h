/* host test stub (tools/coreopt_test.c): a simulated core's registers */
#pragma once
#include <stdbool.h>
#include <stdint.h>
int shell_version(void);
int shell_creg_r8(uint16_t addr);
bool shell_creg_w8(uint16_t addr, uint8_t v);
bool shell_creg_read(uint16_t addr, uint8_t *dst, int n);
bool shell_creg_write(uint16_t addr, const uint8_t *src, int n);
bool shell_creg_block_read(uint16_t addr, uint8_t *dst, int n);
