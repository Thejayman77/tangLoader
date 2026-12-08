#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Bit-banged JTAG master. Pins come from Kconfig (menu "tangLoader JTAG pins").
 * The lines are shared with the Tang Nano 20K's onboard BL616, so the C3 only
 * drives them between jtag_attach() and jtag_release(). */

void jtag_attach(void);   /* TCK/TMS/TDI -> outputs (TCK low, TMS high), TDO input */
void jtag_release(void);  /* all four back to plain inputs, no pulls (hi-Z) */
bool jtag_attached(void);

void jtag_reset(void);                       /* Test-Logic-Reset, then Run-Test/Idle */
void jtag_shift_ir(uint32_t ir, int bits);   /* from/to Run-Test/Idle */
uint32_t jtag_shift_dr(uint32_t out, int bits); /* returns captured TDO bits, LSB first */
void jtag_idle_clocks(int n);                /* TCK cycles in Run-Test/Idle */

/* Streaming DR write for bitstreams (TDO ignored, fast register path).
 * Bytes are shifted MSB first, i.e. in .fs file bit order.
 * begin: Run-Test/Idle -> Shift-DR. stream: call repeatedly; last=true exits
 * on the final bit and returns to Run-Test/Idle. */
void jtag_dr_stream_begin(void);
void jtag_set_fast_delay(int n); /* stream delay loop count per TCK phase */
int jtag_get_fast_delay(void);
void jtag_dr_stream(const uint8_t *data, size_t nbytes, bool last);
/* Bitstream TCK from the SPI2 peripheral (kHz; 0 = bit-bang). The pins are
 * SPI's only between the first stream call and the last one. */
void jtag_set_spi_khz(int khz);
int jtag_get_spi_khz(void);

/* Full-duplex DR scan via Exit2-DR (GW2A SPI pass-through framing).
 * MSB first both ways; rx may be NULL. Starts and ends in Run-Test/Idle. */
void jtag_dr_xfer_exit2(const uint8_t *tx, uint8_t *rx, size_t nbytes);

/* Fast LSB-first full-duplex DR scan (GW_JTAG user registers). rx may be
 * NULL. Starts and ends in Run-Test/Idle. */
void jtag_dr_scan_fast(const uint8_t *tx, uint8_t *rx, int nbits);
void jtag_set_user_ns(uint32_t ns); /* minimum TCK phase length (each half period) */
uint32_t jtag_get_user_ns(void);
/* Diagnostics: interrupts off per byte of a user scan; scans that changed CPU core. */
void jtag_set_user_noirq(bool on);
bool jtag_get_user_noirq(void);
uint32_t jtag_user_migrations(void);
void jtag_set_drive(int cap); /* GPIO drive strength 0..3 for TCK/TMS/TDI, applied on attach */
int jtag_get_drive(void);
void jtag_set_user_sync(bool on); /* wait for each GPIO write to land before timing */
bool jtag_get_user_sync(void);
