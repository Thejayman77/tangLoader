/* release_jtag: BL616 standalone app for the Tang Nano 20K.
 *
 * Sipeed's Partner firmware (flash 0x0) runs this from 0x40000 when no PC USB
 * host is present at power-up. It sets the BL616's four FPGA JTAG pins to
 * inputs with no pulls, so an external master (the tangLoader ESP32-C3 on
 * TP2-TP5) can own the JTAG bus. With a PC connected, Partner keeps its normal
 * USB-JTAG bridge and this app never runs.
 *
 * Nano 20K BL616 JTAG pins: GPIO10 TCK, GPIO12 TDI, GPIO14 TDO, GPIO16 TMS.
 */
#include "bflb_gpio.h"
#include "bflb_mtimer.h"
#include "board.h"

static const uint8_t k_jtag_pins[] = { GPIO_PIN_10, GPIO_PIN_12, GPIO_PIN_14, GPIO_PIN_16 };

int main(void)
{
    board_init();

    struct bflb_device_s *gpio = bflb_device_get_by_name("gpio");
    for (unsigned i = 0; i < sizeof(k_jtag_pins); i++) {
        bflb_gpio_init(gpio, k_jtag_pins[i], GPIO_INPUT | GPIO_FLOAT | GPIO_SMT_EN | GPIO_DRV_0);
    }
    printf("release_jtag: BL616 JTAG pins 10/12/14/16 released (input, no pull)\r\n");

    while (1) {
        bflb_mtimer_delay_ms(1000);
    }
}
