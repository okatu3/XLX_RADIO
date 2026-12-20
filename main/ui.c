#include "ui.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/pulse_cnt.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "oled.h"
#include "sdkconfig.h"
#include "status.h"

static const char *TAG = "ui";

#define TICK_MS        20
#define LONG_PRESS_MS  1000
#define SELECT_IDLE_MS 10000
#define VOL_SAVE_MS    3000           /* volume is written to flash this long after the last turn */

static pcnt_unit_handle_t s_pcnt;

/* ---------------------------------------------------------------- encoder */
static bool encoder_init(void)
{
#if CONFIG_XR_ENC_A >= 0 && CONFIG_XR_ENC_B >= 0
    pcnt_unit_config_t uc = { .high_limit = 1000, .low_limit = -1000 };
    pcnt_channel_handle_t ca, cb;
    pcnt_chan_config_t a = { .edge_gpio_num = CONFIG_XR_ENC_A, .level_gpio_num = CONFIG_XR_ENC_B };
    pcnt_chan_config_t b = { .edge_gpio_num = CONFIG_XR_ENC_B, .level_gpio_num = CONFIG_XR_ENC_A };
    pcnt_glitch_filter_config_t fc = { .max_glitch_ns = 1000 };
    if (pcnt_new_unit(&uc, &s_pcnt) != ESP_OK || pcnt_unit_set_glitch_filter(s_pcnt, &fc) != ESP_OK ||
        pcnt_new_channel(s_pcnt, &a, &ca) != ESP_OK || pcnt_new_channel(s_pcnt, &b, &cb) != ESP_OK) {
        ESP_LOGW(TAG, "encoder setup failed");
        s_pcnt = NULL;
        return false;
    }
    pcnt_channel_set_edge_action(ca, PCNT_CHANNEL_EDGE_ACTION_DECREASE, PCNT_CHANNEL_EDGE_ACTION_INCREASE);
    pcnt_channel_set_level_action(ca, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    pcnt_channel_set_edge_action(cb, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_DECREASE);
    pcnt_channel_set_level_action(cb, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
    gpio_set_pull_mode(CONFIG_XR_ENC_A, GPIO_PULLUP_ONLY);
    gpio_set_pull_mode(CONFIG_XR_ENC_B, GPIO_PULLUP_ONLY);
    pcnt_unit_enable(s_pcnt);
    pcnt_unit_clear_count(s_pcnt);
    pcnt_unit_start(s_pcnt);
    return true;
#else
    return false;
#endif
}

/* Detents turned since the last call (+ = clockwise when A/B are wired as in the README). */
static int encoder_steps(void)
{
    static int base;
    if (!s_pcnt) {
        return 0;
    }
    int c = 0;
    pcnt_unit_get_count(s_pcnt, &c);
    int d = (c - base) / CONFIG_XR_ENC_COUNTS_PER_DETENT;
    base += d * CONFIG_XR_ENC_COUNTS_PER_DETENT;
    if (c > 800 || c < -800) {
        pcnt_unit_clear_count(s_pcnt);
        base -= c;
    }
    return d;
}

static void button_init(void)
{
#if CONFIG_XR_ENC_SW >= 0
    gpio_config_t g = {
        .pin_bit_mask = 1ULL << CONFIG_XR_ENC_SW,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&g);
#endif
}

static bool button_down(void)
{
#if CONFIG_XR_ENC_SW >= 0
    return gpio_get_level(CONFIG_XR_ENC_SW) == 0;
#else
    return false;
#endif
}

/* ---------------------------------------------------------------- display */
static void ago(char *out, size_t n, int64_t us)
{
    int64_t s = (esp_timer_get_time() - us) / 1000000;
    if (s < 60) {
        snprintf(out, n, "%ds", (int)s);
    } else if (s < 3600) {
        snprintf(out, n, "%dm", (int)(s / 60));
    } else {
        snprintf(out, n, "%dh", (int)(s / 3600));
    }
}

static void draw_main(void)
{
    radio_status_t st;
    radio_cfg_t cfg;
    status_get(&st);
    cfg_get(&cfg);
    char b[32];

    oled_clear();
    if (st.cur_reflector[0]) {
        snprintf(b, sizeof(b), "%s %c", st.cur_reflector, st.cur_module);
    } else {
        snprintf(b, sizeof(b), "%s %c", cfg.reflector, cfg.module);
    }
    oled_text2x(0, 0, b);
    if (st.scanning) {
        snprintf(b, sizeof(b), "SCAN %-4s %-6s %s", st.scan_hold ? "HOLD" : "", st.link == LINK_UP ? "" : "...",
                 st.cur_proto == REFL_DCS ? "DCS" : "DEx");
    } else {
        snprintf(b, sizeof(b), "%-11s %s", link_state_name(st.link), st.cur_proto == REFL_DCS ? "DCS" : "DExtra");
    }
    oled_text(0, 2, b);

    if (st.tx_active) {
        oled_text2x(0, 3, "** TX **");
        int secs = (int)((esp_timer_get_time() - st.tx_start_us) / 1000000);
        snprintf(b, sizeof(b), "%-8s %3ds", cfg.callsign, secs);
        oled_text(0, 5, b);
        float db = st.mic_dbfs < -60.0f ? -60.0f : st.mic_dbfs;
        oled_bar(6, (int)((db + 60.0f) * 128.0f / 60.0f));
    } else if (st.tx_note[0] && esp_timer_get_time() - st.tx_note_us < 3000000) {
        oled_text(0, 4, "PTT: NO TX");
        oled_text(0, 5, st.tx_note);
    } else if (st.rx_active) {
        oled_text2x(0, 3, st.rx_my);
        int secs = (int)((esp_timer_get_time() - st.rx_start_us) / 1000000);
        snprintf(b, sizeof(b), "%-4s %3ds", st.rx_suffix, secs);
        oled_text(0, 5, b);
        if (st.rx_msg[0]) {
            oled_text(0, 6, st.rx_msg);
        } else {
            float db = st.rx_dbfs < -60.0f ? -60.0f : st.rx_dbfs;
            oled_bar(6, (int)((db + 60.0f) * 128.0f / 60.0f));
        }
    } else if (st.link == LINK_NO_CALL) {
        oled_text(0, 4, "set callsign:");
        oled_text(0, 5, " call <CALLSIGN>");
    } else if (st.last_my[0]) {
        char a[8];
        ago(a, sizeof(a), st.last_end_us);
        snprintf(b, sizeof(b), "LAST %-8s %s", st.last_my, a);
        oled_text(0, 4, b);
    } else {
        esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        esp_netif_ip_info_t ip;
        if (n && esp_netif_get_ip_info(n, &ip) == ESP_OK && ip.ip.addr) {
            snprintf(b, sizeof(b), "IP " IPSTR, IP2STR(&ip.ip));
            oled_text(0, 4, b);
        }
    }

    if (st.muted) {
        snprintf(b, sizeof(b), "MUTE");
    } else {
        snprintf(b, sizeof(b), "VOL %2d", cfg.volume);
    }
    oled_text(0, 7, b);
    snprintf(b, sizeof(b), "%s", radio_cfg_is_nocall(cfg.callsign) ? "RX ONLY" : cfg.callsign);
    oled_text(21 - (int)strlen(b), 7, b);
    oled_flush();
}

#define SEL_SCAN 26                   /* position after Z in the select menu */

static void draw_select(int pos)
{
    radio_cfg_t cfg;
    scan_cfg_t sc;
    cfg_get(&cfg);
    scan_get(&sc);
    char b[24];
    oled_clear();
    oled_text(0, 0, XR_HAVE_SCAN ? "MODULE / SCAN" : "MODULE");
    if (pos == SEL_SCAN) {
        oled_text2x(0, 2, sc.on ? "SCAN OFF?" : "SCAN ON?");
        snprintf(b, sizeof(b), "%u channel(s)", (unsigned)sc.n);
        oled_text(0, 4, sc.n ? b : "list empty (console)");
    } else {
        snprintf(b, sizeof(b), "%s  %c", cfg.reflector, 'A' + pos);
        oled_text2x(0, 2, b);
    }
    oled_text(0, 5, XR_HAVE_SCAN ? "turn: A..Z, SCAN" : "turn: A..Z");
    oled_text(0, 6, "press: select");
    oled_text(0, 7, "hold: cancel");
    oled_flush();
}

/* ---------------------------------------------------------------- task */
static void ui_task(void *arg)
{
    (void)arg;
    bool selecting = false;
    int sel = 0;                  /* 0..25 = module A..Z, SEL_SCAN = scan on/off */
    int64_t t_down = -1;          /* ms when the button went down, -1 = up */
    bool long_done = false;
    int64_t t_last_input = 0, t_vol_change = -1;
    unsigned redraw = 0;

    for (;;) {
        int64_t t = esp_timer_get_time() / 1000;
        int steps = encoder_steps();
        bool down = button_down();
        bool short_press = false, long_press = false;

        if (down && t_down < 0) {
            t_down = t;
            long_done = false;
        } else if (down && !long_done && t - t_down >= LONG_PRESS_MS) {
            long_press = true;
            long_done = true;
        } else if (!down && t_down >= 0) {
            if (!long_done && t - t_down >= 30) {          /* 30 ms debounce */
                short_press = true;
            }
            t_down = -1;
        }
        if (steps || short_press || long_press) {
            t_last_input = t;
        }

        if (!selecting) {
            if (steps) {
                if (status_muted()) {
                    status_set_muted(false);
                }
                cfg_set_volume(cfg_volume() + steps, false);
                t_vol_change = t;
            }
            if (short_press) {
                status_set_muted(!status_muted());
            }
            if (long_press) {
                radio_cfg_t c;
                cfg_get(&c);
                sel = c.module - 'A';
                selecting = true;
            }
            if (t_vol_change >= 0 && t - t_vol_change > VOL_SAVE_MS) {
                cfg_set_volume(cfg_volume(), true);
                t_vol_change = -1;
            }
        } else {
            if (steps) {
                int npos = XR_HAVE_SCAN ? 27 : 26;   /* SIMPLE: no SCAN item */
                int m = (sel + steps) % npos;
                sel = m < 0 ? m + npos : m;
            }
            if (short_press) {
                scan_cfg_t sc;
                scan_get(&sc);
                if (sel == SEL_SCAN) {
                    if (sc.n > 0) {
                        sc.on = !sc.on;
                        scan_set(&sc, true);
                        ESP_LOGI(TAG, "scan %s", sc.on ? "on" : "off");
                    }
                } else {
                    radio_cfg_t c;
                    cfg_get(&c);
                    if (sc.on) {                           /* choosing a module ends the scan */
                        sc.on = false;
                        scan_set(&sc, true);
                    }
                    if (c.module != 'A' + sel) {
                        c.module = (char)('A' + sel);
                        cfg_set(&c, true);                 /* the link task links to the new module */
                    }
                    ESP_LOGI(TAG, "module %c selected", 'A' + sel);
                }
                selecting = false;
            }
            if (long_press || t - t_last_input > SELECT_IDLE_MS) {
                selecting = false;
            }
        }

        if (oled_present() && (++redraw >= 5 || steps || short_press || long_press)) {   /* about 10 per second */
            redraw = 0;
            if (selecting) {
                draw_select(sel);
            } else {
                draw_main();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
    }
}

bool ui_start(void)
{
    oled_init(CONFIG_XR_I2C_SDA, CONFIG_XR_I2C_SCL);
    encoder_init();
    button_init();
    return xTaskCreatePinnedToCore(ui_task, "ui", 4096, NULL, 4, NULL, 0) == pdPASS;
}
