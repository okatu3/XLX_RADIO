#include "player.h"

#include <math.h>
#include <string.h>

#include "ambe_codec.h"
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

static const char *TAG = "player";

#define RATE        CONFIG_XR_SAMPLE_RATE
#define UP          (RATE / 8000)              /* 1 or 2 output samples per decoded sample */
#define FRAME_OUT   (160 * UP)                 /* output samples (per channel) per 20 ms */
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

static int32_t s_gain_q12 = 4096;              /* volume as a Q12 factor */
static int16_t s_prev;                         /* last sample of the previous frame (interpolation) */

static void update_gain(void)
{
    int v = status_muted() ? 0 : cfg_volume();
    if (v <= 0) {
        s_gain_q12 = 0;
    } else {
        float db = (float)(v - VOLUME_UNITY) * 2.0f;   /* 2 dB per step, step 14 = 0 dB, 20 = +12 dB */
        s_gain_q12 = (int32_t)(4096.0f * powf(10.0f, db / 20.0f));
    }
}

static inline int16_t clip16(int32_t v)
{
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* 160 samples at 8 kHz -> one 20 ms stereo frame on I2S (blocks until the DMA has room: this paces the task). */
static void play_pcm(const int16_t pcm[160])
{
    static int16_t out[FRAME_OUT * 2];
    int k = 0;
    for (int i = 0; i < 160; ++i) {
        int32_t s = ((int32_t)pcm[i] * s_gain_q12) >> 12;
#if UP == 2
        int32_t mid = ((int32_t)s_prev + s) / 2;
        out[k++] = clip16(mid);
        out[k++] = clip16(mid);
#endif
        out[k++] = clip16(s);
        out[k++] = clip16(s);
        s_prev = clip16(s);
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
                ambe_codec_reset();
                active = true;
                buffering = true;
            } else if (it.kind == PI_BEEP) {
                beep_left = 50;
            } else if (active) {
                ring_put(&it);
            }
        }
        update_gain();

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

#if CONFIG_XR_AMP_SD >= 0
    gpio_config_t g = {
        .pin_bit_mask = 1ULL << CONFIG_XR_AMP_SD,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&g);
    amp_enable(false);
#endif

    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.dma_desc_num = 4;
    cc.dma_frame_num = FRAME_OUT;              /* one descriptor = 20 ms */
    cc.auto_clear = true;
    if (i2s_new_channel(&cc, &s_tx, NULL) != ESP_OK) {
        return false;
    }
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = CONFIG_XR_I2S_BCLK,
            .ws = CONFIG_XR_I2S_WS,
            .dout = CONFIG_XR_I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
        },
    };
    if (i2s_channel_init_std_mode(s_tx, &sc) != ESP_OK || i2s_channel_enable(s_tx) != ESP_OK) {
        return false;
    }
    ESP_LOGI(TAG, "I2S %d Hz on BCLK %d WS %d DOUT %d, jitter buffer %d ms", RATE, CONFIG_XR_I2S_BCLK,
             CONFIG_XR_I2S_WS, CONFIG_XR_I2S_DOUT, JITTER * 20);
    /* mbelib-neo needs a fair amount of stack for its synthesis */
    return xTaskCreatePinnedToCore(player_task, "player", 16384, NULL, 10, NULL, 1) == pdPASS;
}
