#include "es8388.h"

#include "esp_log.h"
#include "i2c_bus.h"

static const char *TAG = "es8388";

#define ES_ADDR  0x10
#define CTL_ADDR 0x33                     /* Module Audio's STM32G030 */

static bool s_present;
static int s_gain = 8;                    /* 24 dB */

static bool wr(uint8_t dev, uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_write_to_device(I2C_BUS_PORT, dev, b, 2, pdMS_TO_TICKS(50)) == ESP_OK;
}

static bool rd(uint8_t dev, uint8_t reg, uint8_t *val)
{
    return i2c_master_write_read_device(I2C_BUS_PORT, dev, &reg, 1, val, 1, pdMS_TO_TICKS(50)) == ESP_OK;
}

bool es8388_present(void)
{
    return s_present;
}

bool es8388_set_mic(es_mic_t m)
{
    bool ok;
    if (m == ES_MIC_HEADSET) {
        ok = wr(CTL_ADDR, 0x00, 0) && wr(CTL_ADDR, 0x11, 1);   /* LINE/MIC switch off, headset relay on */
    } else {
        ok = wr(CTL_ADDR, 0x11, 0) && wr(CTL_ADDR, 0x00, 1);
    }
    if (!ok) {
        ESP_LOGW(TAG, "Module Audio controller (0x33) did not answer");
    }
    return ok;
}

bool es8388_set_mic_gain(int step)
{
    if (step < 0 || step > 8) {
        return false;
    }
    s_gain = step;
    return wr(ES_ADDR, 0x09, (uint8_t)((step << 4) | step));   /* ADCCONTROL1: left and right PGA */
}

int es8388_mic_gain(void)
{
    return s_gain;
}

bool es8388_start(void)
{
    if (!i2c_bus_init()) {
        ESP_LOGE(TAG, "no I2C bus (set the OLED SDA/SCL pins)");
        return false;
    }
    uint8_t fw = 0;
    if (rd(CTL_ADDR, 0xFE, &fw)) {
        ESP_LOGI(TAG, "Module Audio controller firmware 0x%02x", fw);
        wr(CTL_ADDR, 0x10, 1);            /* headset wiring CTIA (Tip L, Ring1 R, Ring2 MIC, Sleeve GND) */
        es8388_set_mic(ES_MIC_JACK);
    } else {
        ESP_LOGW(TAG, "no Module Audio controller at 0x33 (a bare ES8388 board is fine)");
    }
    static const uint8_t init[][2] = {
        { 0x08, 0x00 },   /* MASTERMODE: slave */
        { 0x02, 0xFF },   /* CHIPPOWER: all off while setting up */
        { 0x2B, 0x80 },   /* DACCONTROL21 */
        { 0x00, 0x05 },   /* CONTROL1 */
        { 0x01, 0x40 },   /* CONTROL2 */
        { 0x03, 0x00 },   /* ADCPOWER: ADC, PGA and mic bias on */
        { 0x0A, 0x00 },   /* ADCCONTROL2: LINPUT1 / RINPUT1 */
        { 0x0B, 0x00 },   /* ADCCONTROL3 */
        { 0x09, 0x88 },   /* ADCCONTROL1: PGA +24 dB */
        { 0x0C, 0x10 },   /* ADCCONTROL4: I2S, 32-bit words */
        { 0x0D, 0x02 },   /* ADCCONTROL5: MCLK / LRCK = 256 */
        { 0x0F, 0x28 },   /* ADCCONTROL7 */
        { 0x10, 0x00 },   /* ADCCONTROL8/9: ADC digital volume 0 dB */
        { 0x11, 0x00 },
        { 0x12, 0x2A },   /* ADCCONTROL10..14: ALC off (fixed gain, set with esgain; the noise gate works on it) */
        { 0x13, 0xC0 },
        { 0x14, 0x12 },
        { 0x15, 0x06 },
        { 0x16, 0xC3 },
        { 0x04, 0x3C },   /* DACPOWER: DACs on, LOUT1/ROUT1/LOUT2/ROUT2 on */
        { 0x17, 0x20 },   /* DACCONTROL1: I2S, 32-bit words */
        { 0x18, 0x02 },   /* DACCONTROL2: MCLK / LRCK = 256 */
        { 0x19, 0x00 },   /* DACCONTROL3: unmuted */
        { 0x1A, 0x00 },   /* DACCONTROL4/5: DAC digital volume 0 dB */
        { 0x1B, 0x00 },
        { 0x26, 0x00 },   /* DACCONTROL16 */
        { 0x27, 0xD0 },   /* DACCONTROL17: left DAC to left mixer */
        { 0x28, 0x38 },
        { 0x29, 0x38 },
        { 0x2A, 0xD0 },   /* DACCONTROL20: right DAC to right mixer */
        { 0x2B, 0x80 },
        { 0x2E, 0x1E },   /* DACCONTROL24..27: LOUT1/ROUT1/LOUT2/ROUT2 0 dB */
        { 0x2F, 0x1E },
        { 0x30, 0x1E },
        { 0x31, 0x1E },
        { 0x02, 0x00 },   /* CHIPPOWER: all on */
    };
    for (size_t i = 0; i < sizeof(init) / sizeof(init[0]); ++i) {
        if (!wr(ES_ADDR, init[i][0], init[i][1])) {
            ESP_LOGE(TAG, "ES8388 (I2C 0x10) does not answer: check 3.3 V, GND, SDA and SCL");
            return false;
        }
    }
    s_present = true;
    ESP_LOGI(TAG, "ES8388 ready: slave, 32-bit I2S, mic PGA +24 dB, headphone out");
    return true;
}
