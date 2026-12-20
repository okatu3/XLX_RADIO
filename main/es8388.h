#pragma once
/* ES8388 audio codec on M5Stack Module Audio (I2C 0x10, its STM32 controller at 0x33): set up as an I2S slave,
 * 32-bit slots, MCLK = 256 x fs, microphone into the ADC, DAC to the headphone jack. Register values follow
 * m5stack/M5Module-Audio (MIT). */
#include <stdbool.h>

bool es8388_start(void);                 /* after the I2S clocks run */
bool es8388_present(void);

typedef enum { ES_MIC_JACK, ES_MIC_HEADSET } es_mic_t;
bool es8388_set_mic(es_mic_t m);         /* jack = MIC/LINE input (TRS), headset = TRRS headset microphone */
bool es8388_set_mic_gain(int step);      /* analog microphone gain 0..8 = 0..24 dB in 3 dB steps */
int es8388_mic_gain(void);
