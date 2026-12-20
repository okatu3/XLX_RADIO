#include "tx.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ambe_codec.h"
#include "dsp.h"
#include "driver/gpio.h"
#include "esp_adc/adc_continuous.h"
#include "driver/i2s_std.h"
#include "player.h"
#include "audio_pre.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "radio_cfg.h"
#include "sdkconfig.h"
#include "status.h"

static const char *TAG = "tx";

#if CONFIG_XR_ES8388
#define HAVE_TX     (CONFIG_XR_PTT >= 0)      /* microphone through the ES8388 codec (M5Stack Module Audio) */
#define MIC_RANGE   "-32768..32767"
#define RAW_LO      (-32768)
#define RAW_HI      32767
#else
#define HAVE_TX     (CONFIG_XR_MIC_ADC >= 0 && CONFIG_XR_PTT >= 0)
#define MIC_RANGE   "0..4095"
#define RAW_LO      0
#define RAW_HI      4095
#endif
#define ADC_RATE    24000                     /* asked for; the plain ESP32 cannot sample slower than 20 kHz */
#define FIR_TAPS    72                        /* anti-alias low-pass before going down to 8 kHz */
#define RATE_WIN_US 2000000                   /* the real ADC rate is measured over this, continuously */
#define CHUNK       120                       /* ADC results per DMA frame (5 ms) at oversampling 1. Small on purpose: the
                                               * driver keeps 5 DMA frames plus the store buffer in internal RAM */
#define STORE_FR    8                         /* store buffer: 40 ms, room while the player encodes a frame */
#define OS_MAX      4                         /* oversampling: the ADC runs this many times faster and groups of
                                               * results are averaged (each doubling lowers the ADC's own noise) */
#define SUB         4                         /* averaged results are kept in 1/4 LSB units */
#define TOT_MS      (CONFIG_XR_TX_TIMEOUT_S * 1000)

#if CONFIG_IDF_TARGET_ESP32
#define ADC_FORMAT  ADC_DIGI_OUTPUT_FORMAT_TYPE1
#define ADC_CHAN(p) ((p)->type1.channel)
#define ADC_DATA(p) ((p)->type1.data)
#else
#define ADC_FORMAT  ADC_DIGI_OUTPUT_FORMAT_TYPE2
#define ADC_CHAN(p) ((p)->type2.channel)
#define ADC_DATA(p) ((p)->type2.data)
#endif

/* ---------------------------------------------------------------- settings */
typedef struct {
    uint8_t version;
    int8_t mic_db;
    char msg[21];
    int8_t gate_db;                           /* noise gate threshold in dBFS, 0 = off (version 2) */
} tx_cfg_t;

#define GATE_DEFAULT -45
static tx_cfg_t s_cfg = { .version = 2, .mic_db = 0, .gate_db = GATE_DEFAULT };

static void cfg_load(void)
{
    nvs_handle_t h;
    if (nvs_open("xlxradio", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    tx_cfg_t t;
    size_t len = sizeof(t);
    memset(&t, 0, sizeof(t));
    if (nvs_get_blob(h, "tx", &t, &len) == ESP_OK &&
        ((t.version == 1 && len == offsetof(tx_cfg_t, gate_db)) || (t.version == 2 && len == sizeof(t))) &&
        t.mic_db >= TX_MIC_DB_MIN && t.mic_db <= TX_MIC_DB_MAX && memchr(t.msg, 0, sizeof(t.msg))) {
        if (t.version == 1) {
            t.version = 2;
            t.gate_db = GATE_DEFAULT;
        }
        if (t.gate_db != 0 && (t.gate_db < TX_GATE_DB_MIN || t.gate_db > TX_GATE_DB_MAX)) {
            t.gate_db = GATE_DEFAULT;
        }
        s_cfg = t;
    }
    nvs_close(h);
}

static uint8_t s_os = OS_MAX;             /* ADC oversampling (NVS key "micos"), applied at start-up */

static void os_load(void)
{
    nvs_handle_t h;
    uint8_t v;
    if (nvs_open("xlxradio", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "micos", &v) == ESP_OK && (v == 1 || v == 2 || v == 4)) {
            s_os = v;
        }
        nvs_close(h);
    }
}

int tx_mic_os(void)
{
    return s_os;
}

bool tx_set_mic_os(int n)
{
    if (n != 1 && n != 2 && n != 4) {
        return false;
    }
    nvs_handle_t h;
    esp_err_t e = nvs_open("xlxradio", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_u8(h, "micos", (uint8_t)n);
        if (e == ESP_OK) {
            e = nvs_commit(h);
        }
        nvs_close(h);
    }
    return e == ESP_OK;                       /* s_os itself changes at the next start */
}

/* Encoder voicing bias ("micvoice" 0..3, NVS key micvoice). With a noisy microphone the encoder sends the upper bands
 * as unvoiced (noise), which sounds rough; a higher level keeps more of each vowel voiced. 0 = mbelib-neo as is. */
extern float mbe_xr_vbias, mbe_xr_verr;
extern int mbe_xr_nonoise;
#define VOICE_DEFAULT 2
static uint8_t s_voice = VOICE_DEFAULT;

static void voice_apply(void)
{
    static const float bias[4] = { 1.0f, 1.5f, 2.0f, 2.0f }, err[4] = { 0.4f, 0.6f, 0.6f, 0.8f };
    mbe_xr_vbias = bias[s_voice];
    mbe_xr_verr = err[s_voice];
    mbe_xr_nonoise = s_voice == 3;
}

static void voice_load(void)
{
    nvs_handle_t h;
    uint8_t v;
    if (nvs_open("xlxradio", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "micvoice", &v) == ESP_OK && v <= 3) {
            s_voice = v;
        }
        nvs_close(h);
    }
    voice_apply();
}

int tx_mic_voice(void)
{
    return s_voice;
}

bool tx_set_mic_voice(int n)
{
    if (n < 0 || n > 3) {
        return false;
    }
    s_voice = (uint8_t)n;
    voice_apply();
    nvs_handle_t h;
    esp_err_t e = nvs_open("xlxradio", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_u8(h, "micvoice", (uint8_t)n);
        if (e == ESP_OK) {
            e = nvs_commit(h);
        }
        nvs_close(h);
    }
    return e == ESP_OK;
}

/* Microphone processing ("micproc", NVS key micproc): 1 = dstar_pc's audio_pre chain (default), 0 = the plain
 * 250 Hz high-pass and the micgate noise gate. */
static volatile uint8_t s_proc = 1;

static void proc_load(void)
{
    nvs_handle_t h;
    uint8_t v;
    if (nvs_open("xlxradio", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "micproc", &v) == ESP_OK && v <= 1) {
            s_proc = v;
        }
        nvs_close(h);
    }
}

int tx_mic_proc(void)
{
    return s_proc;
}

bool tx_set_mic_proc(int n)
{
    if (n < 0 || n > 1) {
        return false;
    }
    s_proc = (uint8_t)n;
    nvs_handle_t h;
    esp_err_t e = nvs_open("xlxradio", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_u8(h, "micproc", (uint8_t)n);
        if (e == ESP_OK) {
            e = nvs_commit(h);
        }
        nvs_close(h);
    }
    return e == ESP_OK;
}

static bool cfg_save(void)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open("xlxradio", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, "tx", &s_cfg, sizeof(s_cfg));
        if (e == ESP_OK) {
            e = nvs_commit(h);
        }
        nvs_close(h);
    }
    return e == ESP_OK;
}

int tx_mic_db(void)
{
    return s_cfg.mic_db;
}

bool tx_set_mic_db(int db)
{
    if (db < TX_MIC_DB_MIN || db > TX_MIC_DB_MAX) {
        return false;
    }
    s_cfg.mic_db = (int8_t)db;
    return cfg_save();
}

int tx_gate_db(void)
{
    return s_cfg.gate_db;
}

bool tx_set_gate_db(int db)
{
    if (db != 0 && (db < TX_GATE_DB_MIN || db > TX_GATE_DB_MAX)) {
        return false;
    }
    s_cfg.gate_db = (int8_t)db;
    return cfg_save();
}

void tx_get_message(char out[21])
{
    snprintf(out, 21, "%s", s_cfg.msg);
}

bool tx_set_message(const char *msg)
{
    snprintf(s_cfg.msg, sizeof(s_cfg.msg), "%s", msg ? msg : "");
    return cfg_save();
}

bool tx_available(void)
{
    return HAVE_TX;
}

/* ---------------------------------------------------------------- link side */
static QueueHandle_t s_q;

bool tx_next(tx_item_t *it)
{
    return s_q && xQueueReceive(s_q, it, 0) == pdTRUE;
}

/* The AMBE encoder needs about 40 KB of stack (mbe_encodeAmbe2400Parms alone has a 22 KB frame). The plain
 * ESP32 has no room for a second task that big, so the player task, which already has the big stack for the
 * decoder, also encodes (receiving and transmitting never happen at once): this task only reads the
 * microphone and hands 20 ms frames over through s_pcmq; tx_codec_poll() runs in the player task. */
typedef struct {
    uint8_t kind;                             /* tx_kind_t */
    uint8_t mon;                              /* tx_monitor_t: local monitor, do not send */
    int16_t pcm[160];
} pcm_item_t;
static volatile tx_monitor_t s_monitor;

void tx_set_monitor(tx_monitor_t m)
{
    s_monitor = m;
}

/* ---------------------------------------------------------------- recording for analysis */
/* 'micrec' records the next 1.2 s of microphone audio while PTT is held, as the encoder gets it (8 kHz, G.711
 * mu-law), and 'micdump' prints it in base64 so it can be pasted and analysed on a PC. */
#define REC_BYTES 9600
static uint8_t *volatile s_rec;
static volatile unsigned s_rec_n;
static volatile bool s_rec_armed;

static uint8_t mulaw(int16_t pcm)
{
    int x = pcm, sign = 0;
    if (x < 0) {
        x = -x;
        sign = 0x80;
    }
    x += 0x84;
    if (x > 0x7FFF) {
        x = 0x7FFF;
    }
    int exp = 7;
    for (int m = 0x4000; exp > 0 && !(x & m); m >>= 1) {
        exp--;
    }
    int mant = (x >> (exp + 3)) & 0x0F;
    return (uint8_t)~(sign | (exp << 4) | mant);
}

bool tx_rec_arm(void)
{
    if (!s_rec) {
        s_rec = malloc(REC_BYTES);
        if (!s_rec) {
            return false;
        }
    }
    s_rec_n = 0;
    s_rec_armed = true;
    return true;
}

static void rec_frame(const int16_t *pcm)
{
    if (!s_rec_armed || !s_rec) {
        return;
    }
    for (int i = 0; i < 160 && s_rec_n < REC_BYTES; ++i) {
        s_rec[s_rec_n++] = mulaw(pcm[i]);
    }
    if (s_rec_n >= REC_BYTES) {
        s_rec_armed = false;
        ESP_LOGI(TAG, "micrec: 1.2 s recorded; type  micdump");
    }
}

void tx_rec_dump(void (*out)(const char *line))
{
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!s_rec || s_rec_armed || !s_rec_n) {
        out(s_rec_armed ? "still recording: hold PTT and speak\n" : "nothing recorded: type  micrec  then hold PTT\n");
        return;
    }
    char line[80];
    out("MICREC mulaw 8000\n");
    int p = 0;
    for (unsigned i = 0; i < s_rec_n; i += 3) {
        uint32_t v = (uint32_t)s_rec[i] << 16;
        int n = 1;
        if (i + 1 < s_rec_n) {
            v |= (uint32_t)s_rec[i + 1] << 8;
            n++;
        }
        if (i + 2 < s_rec_n) {
            v |= s_rec[i + 2];
            n++;
        }
        line[p++] = b64[(v >> 18) & 63];
        line[p++] = b64[(v >> 12) & 63];
        line[p++] = n > 1 ? b64[(v >> 6) & 63] : '=';
        line[p++] = n > 2 ? b64[v & 63] : '=';
        if (p >= 76) {
            line[p++] = '\n';
            line[p] = 0;
            out(line);
            p = 0;
        }
    }
    if (p) {
        line[p++] = '\n';
        line[p] = 0;
        out(line);
    }
    out("END\n");
    free(s_rec);
    s_rec = NULL;
    s_rec_n = 0;
}

tx_monitor_t tx_monitor(void)
{
    return s_monitor;
}
static QueueHandle_t s_pcmq;

#if HAVE_TX
static void send_item(tx_kind_t k, const uint8_t *ambe)
{
    tx_item_t it = { .kind = (uint8_t)k };
    if (ambe) {
        memcpy(it.ambe, ambe, 9);
    }
    if (xQueueSend(s_q, &it, 0) != pdTRUE) {
        ESP_LOGW(TAG, "link queue full, frame dropped");
    }
}

/* ---------------------------------------------------------------- PTT */
static bool ptt_raw(void)
{
    return gpio_get_level(CONFIG_XR_PTT) == 0;
}

/* Why we may not transmit now (NULL = we may). */
static const char *tx_refusal(void)
{
    radio_cfg_t c;
    radio_status_t st;
    cfg_get(&c);
    status_get(&st);
    if (!c.callsign[0] || radio_cfg_is_nocall(c.callsign)) {
        return "NO CALLSIGN";
    }
    if (st.link != LINK_UP) {
        return "NOT LINKED";
    }
    if (st.rx_active) {
        return "BUSY";                        /* the reflector module carries one stream at a time */
    }
    return NULL;
}

/* ---------------------------------------------------------------- audio */
static volatile bool s_ptt_now;           /* debounced PTT state, for the console */

bool tx_ptt_pressed(void)
{
    return s_ptt_now;
}

static volatile uint32_t s_ovf;            /* ADC results lost: the task did not read in time */

#if !CONFIG_XR_ES8388
static bool IRAM_ATTR on_ovf(adc_continuous_handle_t h, const adc_continuous_evt_data_t *e, void *arg)
{
    (void)h;
    (void)e;
    (void)arg;
    s_ovf++;
    return false;
}
#endif

static uint8_t s_mon_now;                 /* monitor mode of the current PTT press */

static void to_codec(tx_kind_t k, const int16_t *pcm)
{
    static pcm_item_t it;
    it.kind = (uint8_t)k;
    it.mon = s_mon_now;
    if (pcm) {
        memcpy(it.pcm, pcm, sizeof(it.pcm));
    }
    if (xQueueSend(s_pcmq, &it, pdMS_TO_TICKS(k == TXI_VOICE ? 0 : 100)) != pdTRUE) {
        ESP_LOGW(TAG, "encoder behind, frame dropped");
    }
}

/* 2nd-order Butterworth high-pass, 250 Hz at 8000 Hz (RBJ cookbook, Q = 0.7071) */
#define HP_B0 0.87033078f
#define HP_B1 -1.74066156f
#define HP_B2 0.87033078f
#define HP_A1 -1.72377617f
#define HP_A2 0.75754694f

#if !CONFIG_XR_ES8388
static unsigned s_chan;                   /* our ADC1 channel */
static float s_fir[FIR_TAPS];
static float s_hist[2 * FIR_TAPS];
static int s_hpos;
#endif

/* Microphone path after the A/D converter: one PTT press, its statistics and the 20 ms frame being filled. */
static int16_t frame[160];
static int nframe;
static bool ptt;                              /* debounced: the pin must stay changed for 3 readings (60 ms) */
static int ptt_same;
static bool active, latched;                  /* latched: refused or timed out, wait for PTT release */
static int64_t t_start;
/* statistics of one PTT press, printed when it ends */
static int raw_min = RAW_HI, raw_max = RAW_LO;          /* in A/D converter units */
static unsigned clipped, wrong_chan, spikes;
static float hfr[160];
static float hp2_x1, hp2_x2, hp2_y1, hp2_y2;
static float gate_g;
static int gate_hang;
static unsigned gated, frames;
static int peak;
static unsigned lvl_div;

static void on_frame(void)
{
    /* ---- one 20 ms frame */
    /* High-pass at 250 Hz (2nd order Butterworth): hum and rumble under the voice band only make the
     * AMBE encoder warble. */
    float en = 0.0f;
    for (int k = 0; k < 160; ++k) {
        float xin = (float)frame[k];
        float yo = HP_B0 * xin + HP_B1 * hp2_x1 + HP_B2 * hp2_x2 - HP_A1 * hp2_y1 - HP_A2 * hp2_y2;
        hp2_x2 = hp2_x1;
        hp2_x1 = xin;
        hp2_y2 = hp2_y1;
        hp2_y1 = yo;
        hfr[k] = yo;
        en += yo * yo;
    }
    en /= 160.0f;
    float fr_db = en < 1.0f ? -90.0f : 10.0f * log10f(en / (32768.0f * 32768.0f));
    if (++lvl_div >= 5) {
        lvl_div = 0;
        status_mic_level(fr_db);
    }
    /* Noise gate: between words the encoder turns room noise into squeals, so frames below the
     * threshold (after 300 ms of hang time) are sent as silence; the gain ramps over one frame. */
    float g_to = 1.0f;
    if (s_cfg.gate_db != 0) {
        if (fr_db >= (float)s_cfg.gate_db) {
            gate_hang = 15;
        } else if (gate_hang > 0) {
            gate_hang--;
        }
        g_to = gate_hang > 0 ? 1.0f : 0.0f;
        if (!s_proc && g_to == 0.0f && gate_g == 0.0f) {
            gated++;
        }
    }
    if (s_proc) {
        /* dstar_pc's chain (audio_pre.c): 150 Hz high-pass, adaptive noise gate, spectral noise reduction with
         * automatic equaliser, tone, AGC to -16 dBFS with limiter. It runs on every frame, PTT or not, so its
         * noise estimate is ready when PTT is pressed. Replaces the 250 Hz high-pass and the fixed gate. */
        if (!audio_pre_process(frame) && active) {
            gated++;
        }
    } else {
        for (int k = 0; k < 160; ++k) {
            float g = gate_g + (g_to - gate_g) * (float)(k + 1) / 160.0f;
            float v2 = hfr[k] * g;
            frame[k] = (int16_t)(v2 > 32767.0f ? 32767 : v2 < -32768.0f ? -32768 : lrintf(v2));
        }
    }
    gate_g = g_to;
    frames++;
    if (active) {
        rec_frame(frame);
    }

    bool raw = ptt_raw();
    ptt_same = raw != ptt ? ptt_same + 1 : 0;
    if (ptt_same >= 3) {
        ptt = raw;
        ptt_same = 0;
        s_ptt_now = ptt;
        ESP_LOGI(TAG, "PTT %s", ptt ? "pressed" : "released");
    }
    int64_t now = esp_timer_get_time();

    if (!ptt) {
        latched = false;
    }
    if (active) {
        radio_status_t st;
        status_get(&st);
        const char *stop = !ptt ? NULL : s_mon_now ? "" : st.link != LINK_UP ? "LINK LOST"
                           : (now - t_start) / 1000 > TOT_MS ? "TIME OUT" : "";
        if (stop && !stop[0]) {
            to_codec(TXI_VOICE, frame);
        } else {
            to_codec(TXI_END, NULL);
            active = false;
            if (!s_mon_now) {
                status_tx_end();
            }
            ESP_LOGI(TAG, "mic: input %d..%d of " MIC_RANGE ", peak %.1f dBFS, %u samples clipped, %u stray results, %u spikes removed; "
                     "noise gate %d dBFS closed %u of %u frames",
                     raw_min, raw_max, peak ? 20.0 * log10(peak / 32768.0) : -90.0, clipped, wrong_chan,
                     spikes, s_cfg.gate_db, gated, frames);
            if (s_mon_now) {
                ESP_LOGI(TAG, "monitor end");
            } else if (stop) {
                latched = true;
                status_tx_note(stop);
                ESP_LOGW(TAG, "TX stopped: %s", stop);
            } else {
                ESP_LOGI(TAG, "TX end (%d s; free heap %u, lowest %u; mic overflows %u)",
                         (int)((now - t_start) / 1000000), (unsigned)esp_get_free_heap_size(),
                         (unsigned)esp_get_minimum_free_heap_size(), (unsigned)s_ovf);
            }
        }
    } else if (ptt && !latched) {
        s_mon_now = (uint8_t)s_monitor;
        radio_status_t st;
        status_get(&st);
        const char *why = !s_mon_now ? tx_refusal() : st.rx_active ? "BUSY" : NULL;
        raw_min = RAW_HI;
        raw_max = RAW_LO;
        clipped = wrong_chan = spikes = gated = frames = 0;
        gate_g = 0.0f;
        gate_hang = 0;
        peak = 0;
        if (why) {
            latched = true;
            status_tx_note(why);
            ESP_LOGW(TAG, "PTT: cannot transmit (%s)", why);
        } else {
            to_codec(TXI_START, NULL);
            active = true;
            t_start = now;
            if (s_mon_now) {
                ESP_LOGI(TAG, "monitor start (%s): not sent on the air",
                         s_mon_now == TX_MON_RAW ? "raw microphone" : "through the AMBE codec");
            } else {
                status_tx_start();
                ESP_LOGI(TAG, "TX start (free heap %u, lowest %u)", (unsigned)esp_get_free_heap_size(),
                         (unsigned)esp_get_minimum_free_heap_size());
            }
        }
    }
}

/* One sample at 8 kHz, scaled to 16 bits. */
static void put_sample(float v)
{
    if (v > 32767.0f || v < -32768.0f) {
        clipped++;
    }
    int16_t o = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : lrintf(v));
    int a = o < 0 ? -o : o;
    peak = a > peak ? a : peak;
    frame[nframe++] = o;
    if (nframe == 160) {
        nframe = 0;
        on_frame();
    }
}

#if CONFIG_XR_ES8388
/* ES8388: the codec's own ADC samples at exactly 8 kHz with its decimation filter, so no filtering or
 * resampling is needed here; left and right (the same microphone) are averaged. */
static void tx_task_es(void *arg)
{
    i2s_chan_handle_t rx = (i2s_chan_handle_t)arg;
    static int32_t ib[160 * 2];
    float hp_x = 0.0f, hp_y = 0.0f;
    for (;;) {
        size_t got = 0;
        esp_err_t e = i2s_channel_read(rx, ib, sizeof(ib), &got, pdMS_TO_TICKS(200));
        if (e != ESP_OK && got == 0) {
            ESP_LOGW(TAG, "I2S read: %s", esp_err_to_name(e));
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        float gain = powf(10.0f, (float)s_cfg.mic_db / 20.0f);
        for (size_t i = 0; i + 1 < got / sizeof(int32_t); i += 2) {
            float x = ((float)ib[i] + (float)ib[i + 1]) * (0.5f / 65536.0f);   /* 16-bit scale */
            int r = (int)x;
            raw_min = r < raw_min ? r : raw_min;
            raw_max = r > raw_max ? r : raw_max;
            float y = x - hp_x + 0.995f * hp_y;  /* DC blocker */
            hp_x = x;
            hp_y = y;
            put_sample(y * gain);
        }
    }
}
#else
static void tx_task(void *arg)
{
    adc_continuous_handle_t adc = (adc_continuous_handle_t)arg;
    static uint8_t buf[2 * CHUNK * OS_MAX * SOC_ADC_DIGI_RESULT_BYTES];
    const int os = s_os;
    int gsum = 0, gn = 0;                     /* oversampling group being summed */
    /* The ADC does not run at exactly the rate asked for (a plain ESP32 gave 19.7 kHz for 24 kHz), so its real
     * rate is measured against esp_timer and the filtered signal is resampled to exactly 8000 samples/s by
     * linear interpolation; otherwise the voice would sound high and fast and the frames would come too slowly. */
    float fin = ADC_RATE;                     /* measured input rate */
    float step = fin / 8000.0f;               /* input samples per output sample */
    float acc = 0.0f;
    float f_prev = 0.0f;
    uint32_t nin = 0;
    int64_t t_win = 0;
    bool measured = false;
    float hp_x = 2048.0f * SUB, hp_y = 0.0f;  /* DC blocker state */
    int w7[7];
    for (int a = 0; a < 7; ++a) {
        w7[a] = 2048 * SUB;
    }

    for (;;) {
        uint32_t got = 0;
        esp_err_t e = adc_continuous_read(adc, buf, 2 * CHUNK * os * SOC_ADC_DIGI_RESULT_BYTES, &got, 200);
        if (e != ESP_OK) {
            if (e != ESP_ERR_TIMEOUT) {
                ESP_LOGW(TAG, "ADC read: %s", esp_err_to_name(e));
            }
            continue;
        }
        int64_t now_us = esp_timer_get_time();
        if (t_win == 0) {
            t_win = now_us;                   /* start counting from the first block */
        } else {
            nin += got / SOC_ADC_DIGI_RESULT_BYTES;
            if (now_us - t_win >= RATE_WIN_US) {
                float m = (float)((double)nin * 1e6 / (double)(now_us - t_win)) / (float)os;   /* averaged results/s */
                if (!measured) {
                    measured = true;
                    fin = m;
                    dsp_lowpass(s_fir, FIR_TAPS, 3500.0f / fin, 1.0f);
                    ESP_LOGI(TAG, "microphone ADC runs at %.0f Hz x %d (asked %d): resampled to 8000 Hz; overflows %u",
                             (double)fin, os, ADC_RATE * os, (unsigned)s_ovf);
                } else if (m > fin * 0.8f && m < fin * 1.25f) {
                    fin += (m - fin) * 0.1f;  /* follow slow drift, ignore a stall */
                }
                step = fin / 8000.0f;
                nin = 0;
                t_win = now_us;
            }
        }
        float gain = (16.0f / SUB) * powf(10.0f, (float)s_cfg.mic_db / 20.0f);   /* 12-bit ADC -> 16-bit, then gain */
        for (uint32_t i = 0; i + SOC_ADC_DIGI_RESULT_BYTES <= got; i += SOC_ADC_DIGI_RESULT_BYTES) {
            const adc_digi_output_data_t *p = (const adc_digi_output_data_t *)&buf[i];
            if (ADC_CHAN(p) != s_chan) {
                wrong_chan++;                 /* not our pin: a stray result would be a click */
                continue;
            }
            int rv = ADC_DATA(p);
            raw_min = rv < raw_min ? rv : raw_min;
            raw_max = rv > raw_max ? rv : raw_max;
            gsum += rv;
            if (++gn < os) {
                continue;
            }
            rv = gsum * SUB / os;
            gsum = 0;
            gn = 0;
            /* Clicks: a burst of 1..3 wild ADC results (supply or Wi-Fi interference) is replaced by the median of
             * the 7 results around it. A result is wild when it is further from that median than 300 and than
             * 5 times the median distance of the 7 from it, so loud speech (wide but smooth) passes untouched.
             * Output is 3 results (0.15 ms) late. */
            memmove(w7, w7 + 1, 6 * sizeof(int));
            w7[6] = rv;
            int srt[7];
            memcpy(srt, w7, sizeof(srt));
            for (int a = 1; a < 7; ++a) {
                int v = srt[a], b = a - 1;
                while (b >= 0 && srt[b] > v) {
                    srt[b + 1] = srt[b];
                    b--;
                }
                srt[b + 1] = v;
            }
            int med = srt[3];
            int dev[7];
            for (int a = 0; a < 7; ++a) {
                dev[a] = w7[a] > med ? w7[a] - med : med - w7[a];
            }
            for (int a = 1; a < 7; ++a) {
                int v = dev[a], b = a - 1;
                while (b >= 0 && dev[b] > v) {
                    dev[b + 1] = dev[b];
                    b--;
                }
                dev[b + 1] = v;
            }
            int lim = 5 * dev[3] > 300 * SUB ? 5 * dev[3] : 300 * SUB;
            int mid = w7[3];
            if (mid - med > lim || med - mid > lim) {
                mid = med;
                w7[3] = med;
                spikes++;
            }
            float x = (float)mid;
            /* DC blocker (about 20 Hz): the microphone amplifier sits at half the supply */
            float y = x - hp_x + 0.995f * hp_y;
            hp_x = x;
            hp_y = y;
            s_hpos = (s_hpos + FIR_TAPS - 1) % FIR_TAPS;
            s_hist[s_hpos] = s_hist[s_hpos + FIR_TAPS] = y;
            const float *hx = &s_hist[s_hpos];
            float f = 0.0f;
            for (int t = 0; t < FIR_TAPS; ++t) {
                f += s_fir[t] * hx[t];
            }
            acc += 1.0f;
            if (acc < step) {
                f_prev = f;
                continue;
            }
            acc -= step;                      /* the output instant lies acc input samples before this one */
            float v = (f + (f_prev - f) * acc) * gain;
            f_prev = f;
            put_sample(v);
        }
    }
}
#endif /* CONFIG_XR_ES8388 */
#endif

bool tx_start(void)
{
    cfg_load();
    os_load();
    voice_load();
    proc_load();
    audio_pre_init();
#if HAVE_TX
    s_q = xQueueCreate(32, sizeof(tx_item_t));
    s_pcmq = xQueueCreate(8, sizeof(pcm_item_t));   /* 160 ms: an encode can take 50 ms when the flash cache misses */
    if (!s_q || !s_pcmq) {
        return false;
    }
    gpio_config_t g = {
        .pin_bit_mask = 1ULL << CONFIG_XR_PTT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&g);

#if CONFIG_XR_ES8388
    i2s_chan_handle_t rx = player_mic_channel();
    if (!rx) {
        ESP_LOGE(TAG, "no I2S input from the ES8388: no microphone");
        return false;
    }
    ESP_LOGI(TAG, "microphone through the ES8388 at 8000 Hz, PTT on GPIO %d (to GND = transmit)", CONFIG_XR_PTT);
    return xTaskCreatePinnedToCore(tx_task_es, "tx", 6144, rx, 9, NULL, 1) == pdPASS;
#else
    adc_unit_t unit;
    adc_channel_t chan;
    if (adc_continuous_io_to_channel(CONFIG_XR_MIC_ADC, &unit, &chan) != ESP_OK || unit != ADC_UNIT_1) {
        ESP_LOGE(TAG, "GPIO %d is not an ADC1 pin: no microphone", CONFIG_XR_MIC_ADC);
        return false;
    }
    s_chan = (unsigned)chan;
    while (ADC_RATE * s_os > SOC_ADC_SAMPLE_FREQ_THRES_HIGH) {
        s_os /= 2;                            /* ESP32-S3: at most 83 kHz */
    }
    adc_continuous_handle_t adc = NULL;
    adc_continuous_handle_cfg_t hc = {
        .max_store_buf_size = CHUNK * s_os * SOC_ADC_DIGI_RESULT_BYTES * STORE_FR,
        .conv_frame_size = CHUNK * s_os * SOC_ADC_DIGI_RESULT_BYTES,
    };
    if (adc_continuous_new_handle(&hc, &adc) != ESP_OK) {
        return false;
    }
    adc_digi_pattern_config_t pat = {
        .atten = ADC_ATTEN_DB_12,             /* about 0..3.1 V */
        .channel = (uint8_t)chan,
        .unit = ADC_UNIT_1,
        .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH,
    };
    adc_continuous_config_t cc = {
        .pattern_num = 1,
        .adc_pattern = &pat,
        .sample_freq_hz = ADC_RATE * s_os,
        .conv_mode = ADC_CONV_SINGLE_UNIT_1,
        .format = ADC_FORMAT,
    };
    adc_continuous_evt_cbs_t cbs = { .on_pool_ovf = on_ovf };
    adc_continuous_register_event_callbacks(adc, &cbs, NULL);
    if (adc_continuous_config(adc, &cc) != ESP_OK || adc_continuous_start(adc) != ESP_OK) {
        ESP_LOGE(TAG, "ADC start failed");
        return false;
    }
    dsp_lowpass(s_fir, FIR_TAPS, 3500.0f / (float)ADC_RATE, 1.0f);
    ESP_LOGI(TAG, "microphone on GPIO %d (ADC1 channel %d, oversampling x%d), PTT on GPIO %d (to GND = transmit)",
             CONFIG_XR_MIC_ADC, (int)chan, s_os, CONFIG_XR_PTT);
    /* the AMBE encoder needs a large stack; below the player so the speaker is never starved */
    return xTaskCreatePinnedToCore(tx_task, "tx", 6144, adc, 9, NULL, 1) == pdPASS;
#endif
#else
    return true;
#endif
}

/* Player task: encode what the microphone task has queued (returns at once when nothing is waiting). A monitor
 * frame is returned for the player instead (one per call: the player plays one frame each 20 ms). */
bool tx_codec_poll(int16_t out[160])
{
#if HAVE_TX
    static pcm_item_t it;
    static int64_t enc_us, enc_max;
    static unsigned enc_n, enc_total, enc_fail;
    while (s_pcmq && xQueueReceive(s_pcmq, &it, 0) == pdTRUE) {
        if (it.mon) {
            if (it.kind == TXI_START) {
                ambe_encoder_reset();
                ambe_decoder_reset();
            } else if (it.kind == TXI_VOICE) {
                uint8_t ambe[9];
                if (it.mon == TX_MON_RAW) {
                    memcpy(out, it.pcm, sizeof(it.pcm));
                } else if (!ambe_encode_dstar(it.pcm, ambe) || !ambe_decode_dstar(ambe, out)) {
                    memset(out, 0, sizeof(it.pcm));
                }
                return true;
            }
            continue;
        }
        if (it.kind == TXI_START) {
            ambe_encoder_reset();
            enc_us = 0;
            enc_n = 0;
            enc_total = 0;
            enc_fail = 0;
            enc_max = 0;
            send_item(TXI_START, NULL);
        } else if (it.kind == TXI_VOICE) {
            int64_t t0 = esp_timer_get_time();
            uint8_t ambe[9];
            if (ambe_encode_dstar(it.pcm, ambe)) {
                send_item(TXI_VOICE, ambe);
            } else {
                enc_fail++;
            }
            int64_t dt = esp_timer_get_time() - t0;
            enc_us += dt;
            enc_total++;
            if (dt > enc_max) {
                enc_max = dt;
            }
            if (++enc_n == 250) {
                ESP_LOGI(TAG, "encoder: %u us per 20 ms frame, player stack left %u", (unsigned)(enc_us / enc_n),
                         (unsigned)uxTaskGetStackHighWaterMark(NULL));
                enc_us = 0;
                enc_n = 0;
            }
        } else {
            ESP_LOGI(TAG, "encoder: %u frames encoded (%u failed), slowest %u us", enc_total, enc_fail,
                     (unsigned)enc_max);
            send_item(TXI_END, NULL);
        }
    }
#else
    (void)out;
#endif
    return false;
}
