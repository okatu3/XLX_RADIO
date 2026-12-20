#pragma once
/* Software AMBE on an unmodified mbelib-neo. One encoder and one decoder, used from one thread. */
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool ambe_codec_init(void);
/* A new transmission: encoder analysis and prediction and the decoder's history begin afresh. */
void ambe_codec_reset(void);
/* The same for one side only (the decoder for a received call, the encoder for our own transmission). */
void ambe_encoder_reset(void);
void ambe_decoder_reset(void);
/* 160 samples (20 ms, 8 kHz) -> 9 bytes D-STAR AMBE (3600x2400 with FEC). */
bool ambe_encode_dstar(const int16_t pcm[160], uint8_t out9[9]);
bool ambe_decode_dstar(const uint8_t in9[9], int16_t pcm[160]);

/* Encoder rate: false = AMBE 2400 for D-STAR (default), true = AMBE+2 2450 (DMR, YSF DN mode; ysf_pc). In 2450
 * mode ambe_encode_dstar() returns the 49 parameter bits MSB first in out9[0..6] (out9[6] bit 7 = the last bit,
 * the rest and out9[7..8] zero), the layout ambe_decode_2450() takes. Resets the codec. false = out of memory. */
bool ambe_codec_set_2450(bool on);
bool ambe_codec_is_2450(void);
/* The 2450 silence frame in that layout (9 bytes). */
const uint8_t *ambe_codec_silence(void);
/* 49 parameter bits (MSB first, 7 bytes) -> 160 samples. */
bool ambe_decode_2450(const uint8_t in7[7], int16_t pcm[160]);
/* IMBE 7200x4400 (YSF VW, P25): the 8 scrambled bit planes -> 160 samples. errors (may be NULL) = corrected bits. */
bool ambe_decode_imbe(const char imbe_fr[8][23], int16_t pcm[160], int *errors);

#ifdef __cplusplus
}
#endif
