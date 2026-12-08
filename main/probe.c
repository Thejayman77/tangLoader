#include "probe.h"
#include "probe_policy.h"

#include <stdio.h>
#include <stdlib.h>

#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "jtag.h"
#include "sdkconfig.h"

/* Verdict thresholds on (V_pullup - V_pulldown), millivolts.
 * Push-pull driver (~50 ohm) against a ~45K pull: a few mV.
 * Board's 4.7K pulldown on TCK: about 300 mV.
 * Nothing attached: close to the full rail. */
#define DRIVEN_MAX_MV   40
#define UNCLEAR_MAX_MV  150
#define FREE_MIN_MV     1500

static const struct { const char *name; int gpio; } k_pins[] = {
    {"TCK", CONFIG_TL_PIN_TCK},
    {"TMS", CONFIG_TL_PIN_TMS},
    {"TDI", CONFIG_TL_PIN_TDI},
    {"TDO", CONFIG_TL_PIN_TDO},
};

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;

static bool adc_ready(void)
{
    if (s_adc) return true;
    adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = ADC_UNIT_1};
    if (adc_oneshot_new_unit(&ucfg, &s_adc) != ESP_OK) return false;
    adc_cali_curve_fitting_config_t ccfg = {
        .unit_id = ADC_UNIT_1,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&ccfg, &s_cali) != ESP_OK) s_cali = NULL;
    return true;
}

static int read_mv(adc_channel_t ch)
{
    int sum = 0;
    for (int i = 0; i < 16; i++) {
        int raw = 0, mv = 0;
        adc_oneshot_read(s_adc, ch, &raw);
        if (s_cali && adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) sum += mv;
        else sum += raw * 3100 / 4095; /* rough, uncalibrated */
    }
    return sum / 16;
}

bool probe_lines(bool verbose)
{
    if (jtag_attached()) jtag_release();
    if (!adc_ready()) {
        printf("probe: ADC1 init failed\n");
        return false;
    }

    bool clear = true;
    printf("pin  gpio  float  pull-up  pull-down  delta  verdict\n");
    for (size_t i = 0; i < sizeof k_pins / sizeof k_pins[0]; i++) {
        adc_unit_t unit;
        adc_channel_t ch;
        int g = k_pins[i].gpio;
        if (adc_oneshot_io_to_channel(g, &unit, &ch) != ESP_OK || unit != ADC_UNIT_1) {
            printf("%-4s %4d  (not an ADC1 pin; cannot probe)\n", k_pins[i].name, g);
            clear = false;
            continue;
        }
        adc_oneshot_chan_cfg_t cc = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
        adc_oneshot_config_channel(s_adc, ch, &cc); /* leaves the pad analog, no pulls */

        vTaskDelay(pdMS_TO_TICKS(5));
        int v_float = read_mv(ch);
        gpio_pullup_en(g);
        vTaskDelay(pdMS_TO_TICKS(5));
        int v_up = read_mv(ch);
        gpio_pullup_dis(g);
        gpio_pulldown_en(g);
        vTaskDelay(pdMS_TO_TICKS(5));
        int v_down = read_mv(ch);
        gpio_pulldown_dis(g);

        int d = v_up - v_down;
        const char *verdict;
        bool is_tdo = k_pins[i].gpio == CONFIG_TL_PIN_TDO;
        if (probe_blocks_attach(is_tdo, d)) clear = false;
        if (is_tdo) {
            verdict = "FPGA output (S3 input-only; no contention)";
        } else if (d < DRIVEN_MAX_MV) {
            verdict = (v_up + v_down) / 2 > 1650 ? "DRIVEN HIGH" : "DRIVEN LOW";
        } else if (d < UNCLEAR_MAX_MV) {
            verdict = "UNCLEAR (strong pull or weak driver)";
        } else if (d < FREE_MIN_MV) {
            verdict = "resistor-pulled, not driven";
        } else {
            verdict = "free (hi-Z)";
        }
        printf("%-4s %4d  %5d  %7d  %9d  %5d  %s\n", k_pins[i].name, g, v_float, v_up, v_down, d,
               verdict);
    }
    jtag_release(); /* pads back to digital inputs, no pulls */
    if (verbose) {
        printf(clear ? "probe: TCK/TMS/TDI not driven by anything else; safe to attach.\n"
                     : "probe: a line looks driven or unclear; idcode refuses without 'force'.\n");
        if (!s_cali) printf("probe: ADC calibration unavailable; mV values are approximate.\n");
    }
    return clear;
}
