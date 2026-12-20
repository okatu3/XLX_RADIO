/* VERSION 1's audio processing in front of the encoder (main/dv3000_protocol.c of tag v1-final), with the values
 * of setting H fixed. What V1 did inside its modified encoder (pitch before noise reduction, the chip's pause
 * frame) is not here: mbelib-neo is used unmodified. */
#include "audio_pre.h"

#include <math.h>
#include <string.h>
#include "noise_reduce.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define N 160

/* ---- 150 Hz high-pass (2nd-order Butterworth, fs 8 kHz): mains hum and rumble throw a pitch search off */
#define HPF_B0  0.920066f
#define HPF_B1 -1.840132f
#define HPF_B2  0.920066f
#define HPF_A1 -1.833733f
#define HPF_A2  0.846532f
static float s_hpf_x1, s_hpf_x2, s_hpf_y1, s_hpf_y2;

static int16_t clip16(float y)
{
    return (int16_t)(y > 32767.0f ? 32767.0f : (y < -32768.0f ? -32768.0f : y));
}

/* ---- noise gate: follows the noise floor (falls fast, rises slowly), opens for frames clearly above it and
 * stays open for a hang-over that keeps word endings */
#define GATE_RATIO    1.5f        /* open when frame RMS > 1.5 x noise floor */
#define GATE_MIN_RMS  60.0f       /* never open below this (digital silence / dither) */
#define GATE_HANG     10          /* frames kept open after the last loud frame */
static float s_floor;             /* 0 = not initialised */
static int s_gate_hang;
static bool s_gate_prev_open;     /* decision of the previous input frame (the noise reduction delays one frame) */

static bool gate_open(const int16_t *pcm)
{
    float e = 0.0f;
    for (int i = 0; i < N; ++i) {
        e += (float)pcm[i] * (float)pcm[i];
    }
    float rms = sqrtf(e / (float)N);
    if (s_floor <= 0.0f) {
        s_floor = GATE_MIN_RMS;                     /* start low: a stream may start with speech */
    }
    if (rms < s_floor) {
        s_floor = s_floor * 0.9f + rms * 0.1f;      /* fall quickly towards quieter frames */
    } else {
        s_floor *= 1.01f;                           /* rise slowly (+4 dB/s) */
    }
    if (rms > s_floor * GATE_RATIO && rms > GATE_MIN_RMS) {
        s_gate_hang = GATE_HANG;
    } else if (s_gate_hang > 0) {
        s_gate_hang--;
    }
    return s_gate_hang > 0;
}

/* ---- tone: a low shelf at 250 Hz and a peak at 1.7 kHz (RBJ biquads) */
typedef struct { float b0, b1, b2, a1, a2, x1, x2, y1, y2; } tone_t;
static tone_t s_tone_low, s_tone_mid;

static void tone_set(tone_t *t, bool shelf, float f0, float db)
{
    memset(t, 0, sizeof(*t));
    float A = powf(10.0f, db / 40.0f), w = 2.0f * (float)M_PI * f0 / 8000.0f, c = cosf(w), s = sinf(w);
    float b0, b1, b2, a0, a1, a2;
    if (shelf) {                      /* low shelf, slope 1 */
        float beta = 2.0f * sqrtf(A) * (s / 2.0f) * sqrtf(2.0f);
        b0 = A * ((A + 1.0f) - (A - 1.0f) * c + beta);
        b1 = 2.0f * A * ((A - 1.0f) - (A + 1.0f) * c);
        b2 = A * ((A + 1.0f) - (A - 1.0f) * c - beta);
        a0 = (A + 1.0f) + (A - 1.0f) * c + beta;
        a1 = -2.0f * ((A - 1.0f) + (A + 1.0f) * c);
        a2 = (A + 1.0f) + (A - 1.0f) * c - beta;
    } else {                          /* peak, Q 0.8 */
        float alpha = s / (2.0f * 0.8f);
        b0 = 1.0f + alpha * A;
        b1 = -2.0f * c;
        b2 = 1.0f - alpha * A;
        a0 = 1.0f + alpha / A;
        a1 = -2.0f * c;
        a2 = 1.0f - alpha / A;
    }
    t->b0 = b0 / a0; t->b1 = b1 / a0; t->b2 = b2 / a0; t->a1 = a1 / a0; t->a2 = a2 / a0;
}

static void tone_run(tone_t *t, int16_t *pcm)
{
    for (int i = 0; i < N; ++i) {
        float x = (float)pcm[i];
        float y = t->b0 * x + t->b1 * t->x1 + t->b2 * t->x2 - t->a1 * t->y1 - t->a2 * t->y2;
        t->x2 = t->x1; t->x1 = x; t->y2 = t->y1; t->y1 = y;
        pcm[i] = clip16(y);
    }
}

/* ---- speech AGC: follows the level of the speech that passes the gate and sets the gain so that speech comes
 * out near the target. The level is kept between transmissions, so only the first one has to learn it. */
#define AGC_TARGET_DB   (-16.0f)
#define AGC_MAX_DB       24.0f
#define AGC_MIN_DB      (-12.0f)
#define AGC_LEARN_FRAMES 15          /* the first 300 ms of speech: follow quickly */
#define AGC_IGNORE_DB    12.0f       /* frames this far under the level (breaths, word ends) do not move it */
#define AGC_LOW_FRAMES   40          /* 0.8 s of such frames: the voice really got quieter */
static float s_agc_level_db = -30.0f;
static int s_agc_frames, s_agc_low;
static float s_lim_gain;             /* current limiter gain (0 = not started) */

static float agc_gain(const int16_t *pcm)
{
    float e = 0.0f;
    for (int i = 0; i < N; ++i) {
        e += (float)pcm[i] * (float)pcm[i];
    }
    float db = 10.0f * log10f(e / (float)N / (32768.0f * 32768.0f) + 1e-12f);
    float diff = db - s_agc_level_db;
    if (s_agc_frames < AGC_LEARN_FRAMES) {
        s_agc_level_db += diff * (diff > 0.0f ? 0.5f : 0.2f);
        s_agc_frames++;
    } else if (diff > 0.0f) {
        s_agc_level_db += diff * 0.12f;      /* up in about 150 ms */
    } else if (diff > -AGC_IGNORE_DB) {
        s_agc_level_db += diff * 0.015f;     /* down in about 1.3 s */
    } else if (s_agc_low >= AGC_LOW_FRAMES) {
        s_agc_level_db += diff * 0.05f;      /* moved away from the microphone */
    }
    s_agc_low = diff > -AGC_IGNORE_DB ? 0 : s_agc_low + 1;
    float g = AGC_TARGET_DB - s_agc_level_db;
    if (g > AGC_MAX_DB) {
        g = AGC_MAX_DB;
    }
    if (g < AGC_MIN_DB) {
        g = AGC_MIN_DB;
    }
    return powf(10.0f, g / 20.0f);
}

void audio_pre_reset(void)
{
    s_hpf_x1 = s_hpf_x2 = s_hpf_y1 = s_hpf_y2 = 0.0f;
    s_floor = 0.0f;
    s_gate_hang = 0;
    s_gate_prev_open = false;
    s_tone_low.x1 = s_tone_low.x2 = s_tone_low.y1 = s_tone_low.y2 = 0.0f;
    s_tone_mid.x1 = s_tone_mid.x2 = s_tone_mid.y1 = s_tone_mid.y2 = 0.0f;
    s_lim_gain = 0.0f;
    nr_reset();
}

void audio_pre_init(void)
{
    nr_init();                               /* -25 dB floor, over-estimation 1.5, gain smoothed across bins */
    nr_set_auto_eq(true, 20.0f);             /* automatic equaliser, at most 20 dB a band */
    nr_set_eq_blend(0.5f);                   /* target half way between the own voice and other stations */
    tone_set(&s_tone_low, true, 250.0f, -6.0f);
    tone_set(&s_tone_mid, false, 1700.0f, 6.0f);
    audio_pre_reset();
}

bool audio_pre_process(int16_t pcm[160])
{
    for (int i = 0; i < N; ++i) {
        float x = (float)pcm[i];
        float y = HPF_B0 * x + HPF_B1 * s_hpf_x1 + HPF_B2 * s_hpf_x2 - HPF_A1 * s_hpf_y1 - HPF_A2 * s_hpf_y2;
        s_hpf_x2 = s_hpf_x1;
        s_hpf_x1 = x;
        s_hpf_y2 = s_hpf_y1;
        s_hpf_y1 = y;
        pcm[i] = clip16(y);
    }
    /* The gate decides on the signal BEFORE noise reduction (there the background noise is steady); the noise
     * reduction's output frame mixes frames f-1 and f, so it is open if either was. */
    bool open_now = gate_open(pcm);
    bool open = s_gate_prev_open || open_now;
    s_gate_prev_open = open_now;

    nr_process(pcm);
    tone_run(&s_tone_low, pcm);
    tone_run(&s_tone_mid, pcm);

    if (!open) {
        memset(pcm, 0, N * sizeof(int16_t));
        return false;
    }

    /* Gain with a peak limiter: never past about -1 dBFS. Attack is immediate, release +0.2 dB a frame (faster
     * while the AGC is learning); the gain is ramped across the frame (no steps). */
    int peak = 1;
    for (int i = 0; i < N; ++i) {
        int a = pcm[i] < 0 ? -pcm[i] : pcm[i];
        if (a > peak) {
            peak = a;
        }
    }
    float target = agc_gain(pcm);
    float max_g = 29000.0f / (float)peak;
    if (target > max_g) {
        target = max_g;
    }
    float start = s_lim_gain > 0.0f ? s_lim_gain : target;
    if (start > max_g) {
        start = max_g;
    }
    float end = start * (s_agc_frames < AGC_LEARN_FRAMES ? 1.12f : 1.023f);
    if (end > target) {
        end = target;
    }
    for (int i = 0; i < N; ++i) {
        pcm[i] = clip16((float)pcm[i] * (start + (end - start) * (float)i / (float)(N - 1)));
    }
    s_lim_gain = end;
    return true;
}

void audio_pre_seed_noise(const int16_t *pcm, size_t frames)
{
    /* the gate's own measure: frame RMS after the high-pass (own filter state); the median ignores a word or a
     * click in the pre-roll */
    float rms[64], x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;
    size_t n = 0;
    for (size_t f = 0; f < frames && n < 64; ++f) {
        float e = 0.0f;
        for (int i = 0; i < N; ++i) {
            float x = (float)pcm[f * N + i];
            float y = HPF_B0 * x + HPF_B1 * x1 + HPF_B2 * x2 - HPF_A1 * y1 - HPF_A2 * y2;
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            e += y * y;
        }
        if (f >= 2) {                       /* the filter settles during the first frames */
            rms[n++] = sqrtf(e / (float)N);
        }
    }
    if (n == 0) {
        return;
    }
    for (size_t i = 1; i < n; ++i) {        /* insertion sort, n <= 64 */
        float v = rms[i];
        size_t j = i;
        for (; j > 0 && rms[j - 1] > v; --j) {
            rms[j] = rms[j - 1];
        }
        rms[j] = v;
    }
    if (rms[n / 2] > GATE_MIN_RMS) {
        s_floor = rms[n / 2];
    }
}
