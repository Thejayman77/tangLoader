/* marker_test: release_jtag (known to run from 0x40000 on the reference
 * unit) plus only the FPGA-blank marker. Bench diagnostic: if LED0 stops,
 * Partner hands off to 0x40000 on the spare and the usb_jtag image is the
 * problem; if it keeps blinking, the handoff or the marker is.
 */
#include "bflb_gpio.h"
#include "bflb_mtimer.h"
#include "board.h"

#define TCK GPIO_PIN_10
#define TDI GPIO_PIN_12
#define TDO GPIO_PIN_14
#define TMS GPIO_PIN_16

/* ---------------- JTAG (same sequence as main/jtag.c + gowin.c) ---------- */

static struct bflb_device_s *gpio;

static void jtag_attach(void)
{
    gpio = bflb_device_get_by_name("gpio");
    bflb_gpio_init(gpio, TCK, GPIO_OUTPUT | GPIO_FLOAT | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(gpio, TDI, GPIO_OUTPUT | GPIO_FLOAT | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(gpio, TMS, GPIO_OUTPUT | GPIO_FLOAT | GPIO_SMT_EN | GPIO_DRV_1);
    bflb_gpio_init(gpio, TDO, GPIO_INPUT | GPIO_PULLUP | GPIO_SMT_EN);
    bflb_gpio_reset(gpio, TCK);
}

static void half(void) { bflb_mtimer_delay_us(1); }

static int clock_bit(int tms, int tdi)
{
    if (tms) bflb_gpio_set(gpio, TMS); else bflb_gpio_reset(gpio, TMS);
    if (tdi) bflb_gpio_set(gpio, TDI); else bflb_gpio_reset(gpio, TDI);
    half();
    int tdo = bflb_gpio_read(gpio, TDO) ? 1 : 0;
    bflb_gpio_set(gpio, TCK);
    half();
    bflb_gpio_reset(gpio, TCK);
    return tdo;
}

static void jtag_reset(void)
{
    for (int i = 0; i < 6; i++) clock_bit(1, 1);
    clock_bit(0, 1);
}

static uint32_t shift(uint32_t out, int bits)
{
    uint32_t in = 0;
    for (int i = 0; i < bits; i++) in |= (uint32_t)clock_bit(i == bits - 1, (out >> i) & 1) << i;
    clock_bit(1, 1);
    clock_bit(0, 1);
    return in;
}

static uint32_t reg32(uint8_t ir)
{
    clock_bit(1, 1); clock_bit(1, 1); clock_bit(0, 1); clock_bit(0, 1); /* RTI -> Shift-IR */
    shift(ir, 8);
    for (int i = 0; i < 6; i++) clock_bit(0, 1);
    clock_bit(1, 1); clock_bit(0, 1); clock_bit(0, 1);                  /* RTI -> Shift-DR */
    return shift(0xFFFFFFFF, 32);
}

static void cmd(uint8_t ir)
{
    clock_bit(1, 1); clock_bit(1, 1); clock_bit(0, 1); clock_bit(0, 1);
    shift(ir, 8);
    for (int i = 0; i < 6; i++) clock_bit(0, 1);
}

/* Bench marker: blank the FPGA's SRAM (same sequence as main/gowin.c
 * gw_erase_sram) so a running design visibly stops when this app starts. */
static void fpga_blank(void)
{
    jtag_reset();
    cmd(0x15);                                   /* CONFIG_ENABLE */
    for (int i = 0; i < 1000 && !(reg32(0x41) & (1u << 7)); i++) bflb_mtimer_delay_us(100);
    cmd(0x05);                                   /* ERASE_SRAM */
    cmd(0x02);                                   /* NOOP */
    for (int i = 0; i < 1000 && !(reg32(0x41) & (1u << 5)); i++) bflb_mtimer_delay_us(100);
    cmd(0x09);                                   /* XFER_DONE */
    cmd(0x02);
    cmd(0x3A);                                   /* CONFIG_DISABLE */
    cmd(0x02);
}

#ifdef MARKER_PAD
/* Size probe: 24 KB of constant data pushes the startup copy (.itcm_region
 * load address) past 64 KB into the image, like usb_jtag. */
const volatile uint8_t pad_blob[24 * 1024] = { 1 };
#endif

int main(void)
{
    board_init();
    jtag_attach();
    fpga_blank();
    printf("marker_test: FPGA blanked\r\n");
#ifdef MARKER_PAD
    printf("pad %u\r\n", pad_blob[100]);
#endif
    while (1) {
        bflb_mtimer_delay_ms(1000);
    }
}
