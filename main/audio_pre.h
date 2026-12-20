#pragma once
/* Audio in front of the AMBE encoder: VERSION 1's processing chain with the values chosen by ear on a real radio
 * (setting H, 2026-11-09), fixed. The vocoder itself (mbelib-neo) is not touched.
 *   150 Hz high-pass -> noise gate decision -> noise reduction with automatic equaliser (noise_reduce.c, one
 *   frame of delay) -> tone (250 Hz shelf -6 dB, 1.7 kHz peak +6 dB) -> gate -> speech AGC to -16 dBFS with a
 *   peak limiter.
 * One stream, one thread. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void audio_pre_init(void);
/* A new transmission. The AGC keeps the speech level it has learned (the same microphone and distance). */
void audio_pre_reset(void);
/* One frame (160 samples, 8 kHz) in place. false = the gate is closed (a pause): the frame is then all zeros. */
bool audio_pre_process(int16_t pcm[160]);
/* Optional, right after audio_pre_reset: the room heard just before the transmission (whole frames, e.g. the
 * last second of an open microphone). The gate then starts from that noise level instead of learning it at
 * +4 dB/s, which let steady noise (mains hum) through for seconds after PTT. */
void audio_pre_seed_noise(const int16_t *pcm, size_t frames);

#ifdef __cplusplus
}
#endif
