#pragma once
/* Player: jitter buffer -> AMBE decoder (main/ambe_codec.c) -> I2S D/A (MAX98357A, PCM5102A, ...).
 * The link task feeds it; the player task paces itself on the I2S output (20 ms per frame). */
#include <stdbool.h>
#include <stdint.h>
#include "driver/i2s_types.h"

bool player_start(void);

void player_push_start(void);                    /* a new call: reset the decoder, start buffering */
void player_push_voice(const uint8_t ambe[9]);   /* one 20 ms frame */
void player_push_lost(unsigned n);               /* n frames missing in the stream: play silence for them */
void player_push_end(void);                      /* the call ended (after the frames already queued) */

/* Short test tone (1 kHz, 1 s) for checking the wiring. */
void player_push_beep(void);

/* ES8388 build: the I2S receive channel carrying the microphone (NULL otherwise or before player_start). */
i2s_chan_handle_t player_mic_channel(void);
