#pragma once
/* Small helpers for the 8 kHz <-> I2S / ADC rate changes. */

/* Windowed-sinc (Blackman) low-pass, n taps, cutoff fc as a fraction of the sample rate (0..0.5), DC gain `gain`. */
void dsp_lowpass(float *h, int n, float fc, float gain);
