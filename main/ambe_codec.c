/* Software AMBE on an unmodified mbelib-neo (components/mbelib_neo/vendor/mbelib-neo), called the way
 * jcmerg/tcd-mbelib-neo-plugin calls it: one encoder with its prediction history, one decoder with its own,
 * both started afresh for each transmission. No processing of the audio before or after the vocoder.
 * XLX radio: the player task decodes and the transmit task encodes, so every call holds one mutex (mbelib-neo is
 * built without thread-local storage, see components/mbelib_neo/CMakeLists.txt). */
#include "ambe_codec.h"

#include <string.h>
#include <mbelib-neo/mbelib.h>
#include "dv3000_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static SemaphoreHandle_t s_mx;
#define LOCK()   xSemaphoreTake(s_mx, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_mx)

static mbe_ambe2400_encoder *s_enc2400;
static mbe_ambe2450_encoder *s_enc2450;       /* allocated when the 2450 rate is first selected */
static mbe_parms s_enc_cur, s_enc_prev, s_enc_enh;
static mbe_parms s_dec_cur, s_dec_prev, s_dec_enh;
static bool s_initialized;
static bool s_2450;

bool ambe_codec_init(void)
{
    if (s_initialized) {
        return true;
    }
    s_mx = xSemaphoreCreateMutex();
    if (s_mx == NULL) {
        return false;
    }
    s_enc2400 = mbe_ambe2400EncoderAlloc();
    if (s_enc2400 == NULL) {
        DV_LOGE("mbe_ambe2400EncoderAlloc failed (out of memory?)");
        return false;
    }
    mbe_initMbeParms(&s_enc_cur, &s_enc_prev, &s_enc_enh);
    mbe_initMbeParms(&s_dec_cur, &s_dec_prev, &s_dec_enh);
    s_initialized = true;
    DV_LOGI("mbelib-neo %s", mbe_versionString());
    return true;
}

void ambe_encoder_reset(void)
{
    if (!s_initialized) {
        return;
    }
    LOCK();
    mbe_ambe2400EncoderReset(s_enc2400);
    if (s_enc2450) {
        mbe_ambe2450EncoderReset(s_enc2450);
    }
    mbe_initMbeParms(&s_enc_cur, &s_enc_prev, &s_enc_enh);
    UNLOCK();
}

void ambe_decoder_reset(void)
{
    if (!s_initialized) {
        return;
    }
    LOCK();
    mbe_initMbeParms(&s_dec_cur, &s_dec_prev, &s_dec_enh);
    UNLOCK();
}

void ambe_codec_reset(void)
{
    ambe_encoder_reset();
    ambe_decoder_reset();
}

static bool encode_locked(const int16_t pcm[160], uint8_t out9[9])
{
    char bits[49];
    char fr[4][24];

    if (s_2450) {
        if (mbe_encodeAmbe2450ParmsShort(s_enc2450, pcm, bits, &s_enc_cur, &s_enc_prev) < 0) {
            return false;
        }
        mbe_moveMbeParms(&s_enc_cur, &s_enc_prev);
        memset(out9, 0, 9);
        for (int i = 0; i < 49; ++i) {
            if (bits[i] & 1) {
                out9[i >> 3] |= (uint8_t)(0x80u >> (i & 7));
            }
        }
        return true;
    }

    if (mbe_encodeAmbe2400ParmsShort(s_enc2400, pcm, bits, &s_enc_cur, &s_enc_prev) < 0) {
        return false;
    }
    mbe_moveMbeParms(&s_enc_cur, &s_enc_prev);
    return mbe_encodeAmbe3600x2400Frame(bits, fr) >= 0 && mbe_encodeDStarDVData(fr, out9) >= 0;
}

bool ambe_encode_dstar(const int16_t pcm[160], uint8_t out9[9])
{
    if (!s_initialized) {
        return false;
    }
    LOCK();
    bool ok = encode_locked(pcm, out9);
    UNLOCK();
    return ok;
}

bool ambe_decode_dstar(const uint8_t in9[9], int16_t pcm[160])
{
    if (!s_initialized) {
        return false;
    }
    char fr[4][24];
    char bits[49];
    mbe_process_result result;
    mbe_initProcessResult(&result);
    LOCK();
    bool ok = mbe_decodeDStarDVData(in9, fr) >= 0 &&
              mbe_processAmbe3600x2400Frame(pcm, &result, fr, bits, &s_dec_cur, &s_dec_prev, &s_dec_enh) >= 0;
    UNLOCK();
    return ok;
}

bool ambe_codec_set_2450(bool on)
{
    if (on && s_enc2450 == NULL) {
        s_enc2450 = mbe_ambe2450EncoderAlloc();
        if (s_enc2450 == NULL) {
            DV_LOGE("mbe_ambe2450EncoderAlloc failed (out of memory?)");
            return false;
        }
    }
    s_2450 = on;
    ambe_codec_reset();
    return true;
}

bool ambe_codec_is_2450(void)
{
    return s_2450;
}

const uint8_t *ambe_codec_silence(void)
{
    /* b0 = 124: the silence frame of real DMR / YSF equipment */
    static const uint8_t SIL[9] = { 0xF8, 0x01, 0xA9, 0x9F, 0x8C, 0xE0, 0x80, 0x00, 0x00 };
    return SIL;
}

bool ambe_decode_2450(const uint8_t in7[7], int16_t pcm[160])
{
    if (!s_initialized) {
        return false;
    }
    char bits[49];
    for (int i = 0; i < 49; ++i) {
        bits[i] = (char)((in7[i >> 3] >> (7 - (i & 7))) & 1);
    }
    mbe_process_result result;
    mbe_initProcessResult(&result);
    return mbe_processAmbe2450Data(pcm, &result, bits, &s_dec_cur, &s_dec_prev, &s_dec_enh) >= 0;
}

bool ambe_decode_imbe(const char imbe_fr[8][23], int16_t pcm[160], int *errors)
{
    if (!s_initialized) {
        return false;
    }
    char bits[88];
    mbe_process_result result;
    mbe_initProcessResult(&result);
    if (mbe_processImbe7200x4400Frame(pcm, &result, imbe_fr, bits, &s_dec_cur, &s_dec_prev, &s_dec_enh) < 0) {
        return false;
    }
    if (errors) {
        *errors = result.total_errors;
    }
    return true;
}
