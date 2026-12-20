#include "player.h"

#include <math.h>
#include <string.h>

#include "ambe_codec.h"
#include "dsp.h"
#include "dstar.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "status.h"
#include "tx.h"
#if CONFIG_XR_ES8388
#include "es8388.h"
#endif

static const char *TAG = "player";

#define RATE        CONFIG_XR_SAMPLE_RATE
#define UP          (RATE / 8000)              /* output samples per decoded sample */
#define FRAME_OUT   (160 * UP)                 /* output samples (per channel) per 20 ms */
#define TAPS_PHASE  24                         /* interpolation filter taps per output phase */
#if RATE % 8000 != 0 || UP < 1 || UP > 6
#error "CONFIG_XR_SAMPLE_RATE must be 8000, 16000, 24000, 32000, 40000 or 48000"
#endif
/* Speaker I2S port. On the plain ESP32 the ADC's DMA (microphone) needs I2S0, so the speaker takes I2S1. */
#if CONFIG_XR_ES8388
#define SPK_I2S     I2S_NUM_0                  /* full duplex with the ES8388 (MCLK pins belong to I2S0) */
#define MCLK_PIN    CONFIG_XR_I2S_MCLK
#define DIN_PIN     CONFIG_XR_I2S_DIN
#elif CONFIG_IDF_TARGET_ESP32
#define SPK_I2S     I2S_NUM_1
#else
#define SPK_I2S     I2S_NUM_0
#endif
#ifndef MCLK_PIN
#define MCLK_PIN    I2S_GPIO_UNUSED
#define DIN_PIN     I2S_GPIO_UNUSED
#endif
#define JITTER      (CONFIG_XR_JITTER_MS / 20) /* frames buffered before a call starts playing */
#define RING        64                         /* 1.28 s */
#define AMP_OFF_MS  3000                       /* amplifier off this long after the last call */

typedef enum { PI_START, PI_VOICE, PI_LOST, PI_END, PI_BEEP } pi_kind_t;

typedef struct {
    uint8_t kind;
    uint8_t ambe[9];
} pitem_t;

static QueueHandle_t s_q;
static i2s_chan_handle_t s_tx;
static i2s_chan_handle_t s_rx;               /* ES8388 microphone (NULL otherwise) */

i2s_chan_handle_t player_mic_channel(void)
{
    return s_rx;
}

static pitem_t s_ring[RING];
static unsigned s_head, s_count;               /* s_head = oldest */

/* ---------------------------------------------------------------- feeding (link task) */
static void push(pi_kind_t k, const uint8_t *ambe)
{
    pitem_t it = { .kind = (uint8_t)k };
    if (ambe) {
        memcpy(it.ambe, ambe, 9);
    }
    if (xQueueSend(s_q, &it, 0) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, frame dropped");
    }
}

void player_push_start(void)
{
    push(PI_START, NULL);
}

void player_push_voice(const uint8_t ambe[9])
{
    push(PI_VOICE, ambe);
}

void player_push_lost(unsigned n)
{
    while (n--) {
        push(PI_LOST, NULL);
    }
}

void player_push_end(void)
{
    push(PI_END, NULL);
}

void player_push_beep(void)
{
    push(PI_BEEP, NULL);
}

/* ---------------------------------------------------------------- ring */
static void ring_put(const pitem_t *it)
{
    if (s_count == RING) {                     /* far behind (clock drift or a burst): drop the oldest */
        s_head = (s_head + 1) % RING;
        s_count--;
    }
    s_ring[(s_head + s_count) % RING] = *it;
    s_count++;
}

static bool ring_get(pitem_t *it)
{
    if (s_count == 0) {
        return false;
    }
    *it = s_ring[s_head];
    s_head = (s_head + 1) % RING;
    s_count--;
    return true;
}

static bool ring_has_end(void)
{
    for (unsigned i = 0; i < s_count; ++i) {
        if (s_ring[(s_head + i) % RING].kind == PI_END) {
            return true;
        }
    }
    return false;
}

/* ---------------------------------------------------------------- output */
static void amp_enable(bool on)
{
#if CONFIG_XR_AMP_SD >= 0
    gpio_set_level(CONFIG_XR_AMP_SD, on ? 1 : 0);
#else
    (void)on;
#endif
}

static float s_gain = 1.0f;                    /* volume as a linear factor */

static void update_gain(void)
{
    int v = status_muted() ? 0 : cfg_volume();
    if (v <= 0) {
        s_gain = 0.0f;
    } else {
        float db = (float)(v - VOLUME_UNITY) * 2.0f;   /* 2 dB per step, step 14 = 0 dB, 20 = +12 dB */
        s_gain = powf(10.0f, db / 20.0f);
    }
}

static inline int32_t clip32(float v)
{
    /* 16-bit full scale, sent left-aligned in a 32-bit slot */
    if (v > 32767.0f) {
        v = 32767.0f;
    } else if (v < -32768.0f) {
        v = -32768.0f;
    }
    return (int32_t)lrintf(v) << 16;
}

#if UP > 1
/* 8 kHz -> RATE: zero-stuffing interpolation with a polyphase low-pass (3.4 kHz), so the images of the speech
 * band above 4 kHz do not reach the DAC (the MAX98357A and PCM5102A filters only act above RATE / 2). */
static float s_h[UP * TAPS_PHASE];             /* prototype filter, gain UP */
static float s_hist[2 * TAPS_PHASE];           /* last TAPS_PHASE input samples, stored twice (no wrapping) */
static int s_hpos;
#endif

/* 160 samples at 8 kHz -> one 20 ms stereo frame on I2S (blocks until the DMA has room: this paces the task). */
static void play_pcm(const int16_t pcm[160])
{
    static int32_t out[FRAME_OUT * 2];
    int k = 0;
    for (int i = 0; i < 160; ++i) {
        float x = (float)pcm[i] * s_gain;
#if UP > 1
        s_hpos = (s_hpos + TAPS_PHASE - 1) % TAPS_PHASE;
        s_hist[s_hpos] = s_hist[s_hpos + TAPS_PHASE] = x;
        const float *hx = &s_hist[s_hpos];     /* hx[0] = newest */
        for (int p = 0; p < UP; ++p) {
            float y = 0.0f;
            const float *h = &s_h[p];
            for (int t = 0; t < TAPS_PHASE; ++t) {
                y += h[t * UP] * hx[t];
            }
            int32_t v = clip32(y);
            out[k++] = v;
            out[k++] = v;
        }
#else
        int32_t v = clip32(x);
        out[k++] = v;
        out[k++] = v;
#endif
    }
    size_t done = 0;
    i2s_channel_write(s_tx, out, sizeof(out), &done, portMAX_DELAY);
}

static float level_dbfs(const int16_t *p, int n)
{
    double e = 0;
    for (int i = 0; i < n; ++i) {
        e += (double)p[i] * p[i];
    }
    e = e / n;
    return e < 1.0 ? -90.0f : (float)(10.0 * log10(e / (32768.0 * 32768.0)));
}

/* ---------------------------------------------------------------- task */
static void player_task(void *arg)
{
    (void)arg;
    static const int16_t silence[160];
    int16_t pcm[160];
    bool active = false;          /* inside a call */
    bool buffering = false;
    unsigned beep_left = 0;       /* frames of test tone still to play */
    uint32_t beep_phase = 0;
    int64_t last_sound = 0;
    bool amp_on = false;
    unsigned lvl_div = 0;

    for (;;) {
        pitem_t it;
        while (xQueueReceive(s_q, &it, 0) == pdTRUE) {
            if (it.kind == PI_START) {
                s_head = s_count = 0;          /* leftovers of an older call */
                ambe_decoder_reset();
                active = true;
                buffering = true;
            } else if (it.kind == PI_BEEP) {
                beep_left = 50;
            } else if (active) {
                ring_put(&it);
            }
        }
        update_gain();
        static int16_t mon[160];
        bool mon_ready = tx_codec_poll(mon);   /* our own transmission: encode here (see tx.c) */

        if (active && buffering && (s_count >= JITTER || ring_has_end())) {
            buffering = false;
        }
        /* Clock drift between the sender and our I2S crystal: if the buffer keeps growing, skip a frame. */
        if (active && !buffering && s_count > JITTER * 2 + 10) {
            ring_get(&it);
        }

        bool sound = false;
        if (beep_left > 0) {
            for (int i = 0; i < 160; ++i, ++beep_phase) {
                pcm[i] = (int16_t)(8000.0f * sinf(2.0f * 3.14159265f * 1000.0f * (float)beep_phase / 8000.0f));
            }
            beep_left--;
            sound = true;
        } else if (active && !buffering) {
            if (ring_get(&it)) {
                if (it.kind == PI_VOICE) {
                    ambe_decode_dstar(it.ambe, pcm);
                    sound = true;
                } else if (it.kind == PI_LOST) {
                    ambe_decode_dstar(DSTAR_SILENCE_AMBE, pcm);
                    sound = true;
                } else {                       /* PI_END */
                    active = false;
                    status_rx_end();
                }
            } else {
                status_add_underrun();         /* ran dry: wait for a few frames again */
                buffering = true;
                s_count = 0;
            }
        }

        if (!sound && mon_ready) {             /* local microphone monitor ('mictest') */
            memcpy(pcm, mon, sizeof(pcm));
            sound = true;
        }
        if (sound) {
            if (!amp_on) {
                amp_enable(true);
                amp_on = true;
            }
            last_sound = esp_timer_get_time();
            if (++lvl_div >= 5) {              /* 10 updates per second are enough for the display */
                lvl_div = 0;
                status_rx_level(level_dbfs(pcm, 160));
            }
            play_pcm(pcm);
        } else {
            if (amp_on && !active && esp_timer_get_time() - last_sound > (int64_t)AMP_OFF_MS * 1000) {
                amp_enable(false);
                amp_on = false;
            }
            play_pcm(silence);
        }
    }
}

bool player_start(void)
{
    s_q = xQueueCreate(128, sizeof(pitem_t));
    if (!s_q || !ambe_codec_init()) {
        return false;
    }
#if UP > 1
    dsp_lowpass(s_h, UP * TAPS_PHASE, 3500.0f / (float)RATE, (float)UP);
#endif

#if CONFIG_XR_AMP_SD >= 0
    gpio_config_t g = {
        .pin_bit_mask = 1ULL << CONFIG_XR_AMP_SD,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&g);
    amp_enable(false);
#endif

    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(SPK_I2S, I2S_ROLE_MASTER);
    int per_desc = FRAME_OUT;                  /* a DMA descriptor holds at most 4092 bytes (8 per frame here) */
    while (per_desc > 480) {
        per_desc /= 2;
    }
    cc.dma_frame_num = per_desc;
    cc.dma_desc_num = 2 * (FRAME_OUT / per_desc);   /* 40 ms in all (15 KB at 48 kHz: RAM is short on the ESP32) */
    cc.auto_clear = true;
#if CONFIG_XR_ES8388
    if (i2s_new_channel(&cc, &s_tx, &s_rx) != ESP_OK) {
#else
    if (i2s_new_channel(&cc, &s_tx, NULL) != ESP_OK) {
#endif
        return false;
    }
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        /* 32-bit slots (BCK = 64 x fs): the PCM5102A's PLL locks on BCK with SCK tied low; the MAX98357A takes it too */
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = MCLK_PIN,
            .bclk = CONFIG_XR_I2S_BCLK,
            .ws = CONFIG_XR_I2S_WS,
            .dout = CONFIG_XR_I2S_DOUT,
            .din = DIN_PIN,
        },
    };
    if (i2s_channel_init_std_mode(s_tx, &sc) != ESP_OK) {
        return false;
    }
#if CONFIG_XR_ES8388
    if (i2s_channel_init_std_mode(s_rx, &sc) != ESP_OK || i2s_channel_enable(s_rx) != ESP_OK) {
        return false;
    }
#endif
    if (i2s_channel_enable(s_tx) != ESP_OK) {
        return false;
    }
#if CONFIG_XR_ES8388
    if (!es8388_start()) {                     /* registers after MCLK runs */
        ESP_LOGE(TAG, "ES8388 not found on I2C (SDA %d SCL %d)", CONFIG_XR_I2C_SDA, CONFIG_XR_I2C_SCL);
    }
#endif
    ESP_LOGI(TAG, "I2S%d %d Hz 32-bit on BCLK %d WS %d DOUT %d, jitter buffer %d ms", (int)SPK_I2S, RATE, CONFIG_XR_I2S_BCLK,
             CONFIG_XR_I2S_WS, CONFIG_XR_I2S_DOUT, JITTER * 20);
    /* mbelib-neo needs a lot of stack: about 31 KB measured on a plain ESP32 while encoding (run here too, see
     * tx.c) and decoding; 36 KB left 4.5 KB unused in the field (encoder log "player stack left") */
    return xTaskCreatePinnedToCore(player_task, "player", 36 * 1024, NULL, 10, NULL, 1) == pdPASS;
}
