/* jtag.h dispatcher: every call goes to the transport link.c selected at
 * start-up (direct GPIO JTAG until then: its pins are the only ones that must
 * be put in a safe state before anything else runs). */
#include "jtag.h"

static const jtag_backend_t *s_be = &jtag_direct_backend;

void jtag_select(const jtag_backend_t *b) { s_be = b; }
const jtag_backend_t *jtag_backend(void) { return s_be; }

void jtag_attach(void) { s_be->attach(); }
void jtag_release(void) { s_be->release(); }
bool jtag_attached(void) { return s_be->attached(); }
void jtag_reset(void) { s_be->reset(); }
void jtag_shift_ir(uint32_t ir, int bits) { s_be->shift_ir(ir, bits); }
uint32_t jtag_shift_dr(uint32_t out, int bits) { return s_be->shift_dr(out, bits); }
void jtag_idle_clocks(int n) { s_be->idle_clocks(n); }
void jtag_dr_stream_begin(void) { s_be->dr_stream_begin(); }
void jtag_set_fast_delay(int n) { s_be->set_fast_delay(n); }
int jtag_get_fast_delay(void) { return s_be->get_fast_delay(); }
void jtag_dr_stream(const uint8_t *data, size_t nbytes, bool last) { s_be->dr_stream(data, nbytes, last); }
void jtag_set_spi_khz(int khz) { s_be->set_spi_khz(khz); }
int jtag_get_spi_khz(void) { return s_be->get_spi_khz(); }
void jtag_dr_xfer_exit2(const uint8_t *tx, uint8_t *rx, size_t nbytes) { s_be->dr_xfer_exit2(tx, rx, nbytes); }
void jtag_dr_scan_fast(const uint8_t *tx, uint8_t *rx, int nbits) { s_be->dr_scan_fast(tx, rx, nbits); }
void jtag_set_user_ns(uint32_t ns) { s_be->set_user_ns(ns); }
uint32_t jtag_get_user_ns(void) { return s_be->get_user_ns(); }
void jtag_set_user_noirq(bool on) { s_be->set_user_noirq(on); }
bool jtag_get_user_noirq(void) { return s_be->get_user_noirq(); }
uint32_t jtag_user_migrations(void) { return s_be->user_migrations(); }
void jtag_set_drive(int cap) { s_be->set_drive(cap); }
int jtag_get_drive(void) { return s_be->get_drive(); }
void jtag_set_user_sync(bool on) { s_be->set_user_sync(on); }
bool jtag_get_user_sync(void) { return s_be->get_user_sync(); }
const jtag_accel_t * jtag_accel(void) { return s_be->accel(); }
