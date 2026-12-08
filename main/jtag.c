#include "jtag.h"
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "hal/gpio_ll.h" /* inline register access, portable across C3/S3 */
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_rom_gpio.h"
#include "freertos/FreeRTOS.h"
#include "esp_rom_sys.h"
#include "soc/gpio_sig_map.h"
#include "soc/gpio_struct.h"
#include "soc/spi_periph.h"
#include "sdkconfig.h"
#include <stdio.h>

#define TCK CONFIG_TL_PIN_TCK
#define TMS CONFIG_TL_PIN_TMS
#define TDI CONFIG_TL_PIN_TDI
#define TDO CONFIG_TL_PIN_TDO
#define HALF_US CONFIG_TL_JTAG_HALF_PERIOD_US

static bool s_attached;
static int s_drive = 1;
void jtag_set_drive(int cap) { s_drive = cap < 0 ? 0 : cap > 3 ? 3 : cap; }
int jtag_get_drive(void) { return s_drive; }

static void pins_input(void)
{
    gpio_config_t c = {
        .pin_bit_mask = (1ULL << TCK) | (1ULL << TMS) | (1ULL << TDI) | (1ULL << TDO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&c);
}

static bool s_spi_on; /* a stream is using SPI */
static void spi_end(void);

void jtag_release(void)
{
    if (s_spi_on) spi_end(); /* a stream that ended early: pins back to GPIO first */
    pins_input();
    s_attached = false;
}

void jtag_attach(void)
{
    /* Set levels before enabling the drivers so the first edge is clean:
     * TCK idles low (the board has a 4.7K pulldown on it), TMS high keeps the
     * TAP heading to Test-Logic-Reset. */
    gpio_set_level(TCK, 0);
    gpio_set_level(TMS, 1);
    gpio_set_level(TDI, 1);
    gpio_config_t out = {
        .pin_bit_mask = (1ULL << TCK) | (1ULL << TMS) | (1ULL << TDI),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&out);
    /* Drive strength (0 weakest .. 3 strongest). Cap 1 softened edges on the C3;
     * see jtag_set_drive. */
    gpio_set_drive_capability(TCK, (gpio_drive_cap_t)s_drive);
    gpio_set_drive_capability(TMS, (gpio_drive_cap_t)s_drive);
    gpio_set_drive_capability(TDI, (gpio_drive_cap_t)s_drive);
    gpio_config_t in = {
        .pin_bit_mask = 1ULL << TDO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, /* reads 1s if TDO is not driven */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&in);
    s_attached = true;
}

bool jtag_attached(void) { return s_attached; }

/* One TCK cycle. The target samples TMS/TDI on the rising edge and updates
 * TDO on the falling edge, so TDO is read before the rising edge. */
static int clock_bit(int tms, int tdi)
{
    gpio_set_level(TMS, tms);
    gpio_set_level(TDI, tdi);
    esp_rom_delay_us(HALF_US);
    int tdo = gpio_get_level(TDO);
    gpio_set_level(TCK, 1);
    esp_rom_delay_us(HALF_US);
    gpio_set_level(TCK, 0);
    return tdo;
}

void jtag_reset(void)
{
    for (int i = 0; i < 6; i++) clock_bit(1, 1); /* any state -> Test-Logic-Reset */
    clock_bit(0, 1);                             /* -> Run-Test/Idle */
}

static uint32_t shift(uint32_t out, int bits)
{
    uint32_t in = 0;
    for (int i = 0; i < bits; i++) {
        int last = (i == bits - 1);
        int tdo = clock_bit(last, (out >> i) & 1); /* last bit exits to Exit1 */
        in |= (uint32_t)tdo << i;
    }
    clock_bit(1, 1); /* Exit1 -> Update */
    clock_bit(0, 1); /* Update -> Run-Test/Idle */
    return in;
}

void jtag_shift_ir(uint32_t ir, int bits)
{
    clock_bit(1, 1); /* RTI -> Select-DR */
    clock_bit(1, 1); /* -> Select-IR */
    clock_bit(0, 1); /* -> Capture-IR */
    clock_bit(0, 1); /* -> Shift-IR */
    shift(ir, bits);
}

uint32_t jtag_shift_dr(uint32_t out, int bits)
{
    clock_bit(1, 1); /* RTI -> Select-DR */
    clock_bit(0, 1); /* -> Capture-DR */
    clock_bit(0, 1); /* -> Shift-DR */
    return shift(out, bits);
}

void jtag_idle_clocks(int n)
{
    for (int i = 0; i < n; i++) clock_bit(0, 1);
}

void jtag_dr_stream_begin(void)
{
    clock_bit(1, 1); /* RTI -> Select-DR */
    clock_bit(0, 1); /* -> Capture-DR */
    clock_bit(0, 1); /* -> Shift-DR */
}

/* Fast path: direct GPIO set/clear registers, TMS held low (Shift-DR).
 * Optional delay loop per phase (speed command / TL_JTAG_FAST_DELAY). */
static int s_fast_delay = CONFIG_TL_JTAG_FAST_DELAY;
void jtag_set_fast_delay(int n) { s_fast_delay = n < 0 ? 0 : n; }
int jtag_get_fast_delay(void) { return s_fast_delay; }

static inline void phase_delay(void)
{
    for (volatile int i = 0; i < s_fast_delay; i++) {
    }
}
#define PHASE_NOPS() phase_delay()

static inline void fast_bit(int tdi)
{
    if (tdi) gpio_ll_set_level(&GPIO, TDI, 1);
    else gpio_ll_set_level(&GPIO, TDI, 0);
    PHASE_NOPS();
    gpio_ll_set_level(&GPIO, TCK, 1);
    PHASE_NOPS();
    gpio_ll_set_level(&GPIO, TCK, 0);
}

/* SPI path for bitstreams: in Shift-DR with TMS held low, a DR write is SPI
 * mode 0, MSB first (TDI changes on the falling edge, the FPGA samples on the
 * rising one). SPI2 drives TCK (SCLK) and TDI (MOSI) through the GPIO matrix
 * only during the stream; the pins go back to plain GPIO before the final bit
 * (TMS=1), which is bit-banged as before. Two DMA buffers: one is filled while
 * the other goes out. 0 kHz = bit-bang only. */
#define SPI_BUF 8192
static int s_spi_khz = CONFIG_TL_JTAG_SPI_KHZ;
static spi_device_handle_t s_spi;
static int s_spi_dev_khz;
static uint8_t *s_sbuf[2];
static spi_transaction_t s_st[2];
static int s_sb, s_sfill, s_inflight;

void jtag_set_spi_khz(int khz) { s_spi_khz = khz < 0 ? 0 : khz; }
int jtag_get_spi_khz(void) { return s_spi_khz; }

static bool spi_ready(void)
{
    if (!s_spi_khz) return false;
    if (s_spi && s_spi_dev_khz == s_spi_khz) return true;
    if (s_spi) {
        spi_bus_remove_device(s_spi);
        s_spi = NULL;
    } else {
        spi_bus_config_t bus = {
            .mosi_io_num = -1, .miso_io_num = -1, .sclk_io_num = -1,
            .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = SPI_BUF,
        };
        if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
            printf("jtag: SPI bus init failed, bit-banging\n");
            s_spi_khz = 0;
            return false;
        }
        for (int i = 0; i < 2; i++) s_sbuf[i] = heap_caps_malloc(SPI_BUF, MALLOC_CAP_DMA);
    }
    spi_device_interface_config_t dev = {
        .mode = 0, .clock_speed_hz = s_spi_khz * 1000, .spics_io_num = -1, .queue_size = 2,
    };
    if (!s_sbuf[0] || !s_sbuf[1] || spi_bus_add_device(SPI2_HOST, &dev, &s_spi) != ESP_OK) {
        printf("jtag: SPI device setup failed, bit-banging\n");
        s_spi = NULL;
        s_spi_khz = 0;
        return false;
    }
    s_spi_dev_khz = s_spi_khz;
    return true;
}

static void spi_wait_one(void)
{
    spi_transaction_t *t;
    spi_device_get_trans_result(s_spi, &t, portMAX_DELAY);
    s_inflight--;
}

static void spi_send_buf(void)
{
    if (!s_sfill) return;
    if (s_inflight == 2) spi_wait_one(); /* the other buffer's transfer is older */
    spi_transaction_t *t = &s_st[s_sb];
    memset(t, 0, sizeof *t);
    t->length = (size_t)s_sfill * 8;
    t->tx_buffer = s_sbuf[s_sb];
    spi_device_queue_trans(s_spi, t, portMAX_DELAY);
    s_inflight++;
    s_sb ^= 1;
    s_sfill = 0;
    if (s_inflight == 2) spi_wait_one(); /* the buffer about to be filled must be free */
}

static void spi_push(const uint8_t *d, size_t n)
{
    while (n) {
        size_t k = SPI_BUF - s_sfill < n ? SPI_BUF - s_sfill : n;
        memcpy(s_sbuf[s_sb] + s_sfill, d, k);
        s_sfill += k, d += k, n -= k;
        if (s_sfill == SPI_BUF) spi_send_buf();
    }
}

static void spi_end(void)
{
    spi_send_buf();
    while (s_inflight) spi_wait_one();
    gpio_ll_set_level(&GPIO, TCK, 0);
    esp_rom_gpio_connect_out_signal(TCK, SIG_GPIO_OUT_IDX, false, false);
    esp_rom_gpio_connect_out_signal(TDI, SIG_GPIO_OUT_IDX, false, false);
    s_spi_on = false;
}

void jtag_dr_stream(const uint8_t *data, size_t nbytes, bool last)
{
    gpio_set_level(TMS, 0);
    size_t full = last && nbytes ? nbytes - 1 : nbytes;
    if (!s_spi_on && full && spi_ready()) { /* hand TCK/TDI to SPI2 for the stream */
        gpio_ll_set_level(&GPIO, TCK, 0);
        s_sb = s_sfill = s_inflight = 0;
        esp_rom_gpio_connect_out_signal(TCK, spi_periph_signal[SPI2_HOST].spiclk_out, false, false);
        esp_rom_gpio_connect_out_signal(TDI, spi_periph_signal[SPI2_HOST].spid_out, false, false);
        s_spi_on = true;
    }
    if (s_spi_on) {
        spi_push(data, full);
        if (last) spi_end();
    } else
        for (size_t i = 0; i < full; i++) {
            uint8_t b = data[i];
            for (int k = 7; k >= 0; k--) fast_bit((b >> k) & 1);
        }
    if (last && nbytes) {
        uint8_t b = data[nbytes - 1];
        for (int k = 7; k >= 1; k--) fast_bit((b >> k) & 1);
        clock_bit(1, b & 1); /* final bit with TMS=1 -> Exit1-DR */
        clock_bit(1, 1);     /* -> Update-DR */
        clock_bit(0, 1);     /* -> Run-Test/Idle */
    }
}

/* Fast full-duplex DR scan entered through Exit2-DR, as openFPGALoader does for
 * GW2A SPI access (set_state(EXIT2_DR) then shiftDR). From Run-Test/Idle:
 * Select-DR, Capture-DR, Exit1-DR, Pause-DR, Exit2-DR, Shift-DR. Bytes go out
 * MSB first; TDO is captured MSB first into rx (if not NULL). Ends in RTI. */
void jtag_dr_xfer_exit2(const uint8_t *tx, uint8_t *rx, size_t nbytes)
{
    clock_bit(1, 1); /* RTI -> Select-DR */
    clock_bit(0, 1); /* -> Capture-DR */
    clock_bit(1, 1); /* -> Exit1-DR */
    clock_bit(0, 1); /* -> Pause-DR */
    clock_bit(1, 1); /* -> Exit2-DR */
    clock_bit(0, 1); /* -> Shift-DR (no shift on this edge) */
    gpio_set_level(TMS, 0);
    for (size_t i = 0; i < nbytes; i++) {
        uint8_t b = tx ? tx[i] : 0, in = 0;
        int lastbyte = (i == nbytes - 1);
        for (int k = 7; k >= 0; k--) {
            int bit = (b >> k) & 1;
            if (lastbyte && k == 0) {
                in |= (uint8_t)clock_bit(1, bit); /* last bit -> Exit1-DR */
                break;
            }
            if (bit) gpio_ll_set_level(&GPIO, TDI, 1);
            else gpio_ll_set_level(&GPIO, TDI, 0);
            PHASE_NOPS();
            in |= (uint8_t)(gpio_ll_get_level(&GPIO, TDO) << k);
            gpio_ll_set_level(&GPIO, TCK, 1);
            PHASE_NOPS();
            gpio_ll_set_level(&GPIO, TCK, 0);
        }
        if (rx) rx[i] = in;
    }
    clock_bit(1, 1); /* Exit1 -> Update-DR */
    clock_bit(0, 1); /* -> Run-Test/Idle */
}

/* Fast LSB-first full-duplex DR scan for the GW_JTAG user registers (shell).
 * nbits bits from tx (byte 0 bit 0 first); captured bits go to rx (may be
 * NULL). TAP transitions use the slow clock_bit; the payload uses the register
 * path. Each TCK phase lasts at least s_user_ns, timed with the CPU cycle
 * counter: the shell sees an edge only after its synchroniser and filter
 * (FILT + 3 core clocks), so both phases must be well longer than that
 * (docs/SHELL.md). Starts and ends in Run-Test/Idle. */
static uint32_t s_user_ns = 1000, s_user_cyc = 240;
void jtag_set_user_ns(uint32_t ns)
{
    s_user_ns = ns < 50 ? 50 : ns;
    s_user_cyc = s_user_ns * (uint32_t)CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ / 1000;
}
uint32_t jtag_get_user_ns(void) { return s_user_ns; }

static inline void user_delay(void)
{
    uint32_t t0 = esp_cpu_get_cycle_count();
    while (esp_cpu_get_cycle_count() - t0 < s_user_cyc) {
    }
}

static bool s_user_noirq, s_user_sync = true; /* sync: see pin_sync; off only for diagnostics */
void jtag_set_user_sync(bool on) { s_user_sync = on; }
bool jtag_get_user_sync(void) { return s_user_sync; }

/* Make sure a GPIO write has reached the pin before timing the phase: a
 * read-back of the output register cannot complete before the write. */
static inline void pin_sync(void)
{
    if (s_user_sync) {
        __asm__ __volatile__("memw");
        (void)GPIO.out;
    }
}
static uint32_t s_migrations;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
void jtag_set_user_noirq(bool on) { s_user_noirq = on; }
bool jtag_get_user_noirq(void) { return s_user_noirq; }
uint32_t jtag_user_migrations(void) { return s_migrations; }

void jtag_dr_scan_fast(const uint8_t *tx, uint8_t *rx, int nbits)
{
    int core0 = xPortGetCoreID();
    clock_bit(1, 1); /* RTI -> Select-DR */
    clock_bit(0, 1); /* -> Capture-DR */
    clock_bit(0, 1); /* -> Shift-DR */
    gpio_set_level(TMS, 0);
    if (rx) memset(rx, 0, (size_t)(nbits + 7) / 8);
    for (int i = 0; i < nbits; i++) {
        if (s_user_noirq && (i & 7) == 0) portENTER_CRITICAL(&s_mux);
        int bit = tx ? (tx[i >> 3] >> (i & 7)) & 1 : 0;
        int tdo;
        if (i == nbits - 1) {
            tdo = clock_bit(1, bit); /* last bit -> Exit1-DR */
        } else {
            gpio_ll_set_level(&GPIO, TDI, bit);
            pin_sync();
            user_delay();
            tdo = gpio_ll_get_level(&GPIO, TDO);
            gpio_ll_set_level(&GPIO, TCK, 1);
            pin_sync();
            user_delay();
            gpio_ll_set_level(&GPIO, TCK, 0);
            pin_sync();
        }
        if (rx && tdo) rx[i >> 3] |= (uint8_t)(1u << (i & 7));
        if (s_user_noirq && ((i & 7) == 7 || i == nbits - 1)) portEXIT_CRITICAL(&s_mux);
    }
    if (xPortGetCoreID() != core0) s_migrations++;
    clock_bit(1, 1); /* Exit1 -> Update-DR */
    clock_bit(0, 1); /* -> Run-Test/Idle */
}
