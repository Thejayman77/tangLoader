#pragma once
#include <stdbool.h>
static bool test_pc_connected;
static inline bool usb_serial_jtag_is_connected(void) { return test_pc_connected; }
