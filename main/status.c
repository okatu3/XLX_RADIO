#include "status.h"

#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static SemaphoreHandle_t s_mx;
static radio_status_t s_st;
static radio_cfg_t s_cfg;
static uint32_t s_gen;
static scan_cfg_t s_scan;

#define LOCK()   xSemaphoreTake(s_mx, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_mx)

void status_init(const radio_cfg_t *cfg)
{
    s_mx = xSemaphoreCreateMutex();
    memset(&s_st, 0, sizeof(s_st));
    s_st.link = LINK_NO_WIFI;
    s_cfg = *cfg;
    s_gen = 1;
    scan_cfg_load(&s_scan);
}

void status_get(radio_status_t *out)
{
    LOCK();
    *out = s_st;
    UNLOCK();
}

void status_set_link(link_state_t s)
{
    LOCK();
    s_st.link = s;
    UNLOCK();
}

void status_set_addr(const char *ip, uint16_t port)
{
    LOCK();
    snprintf(s_st.addr, sizeof(s_st.addr), "%s", ip);
    s_st.port = port;
    UNLOCK();
}

void status_set_target(const char *reflector, char module, uint8_t proto, bool scanning, int idx)
{
    LOCK();
    snprintf(s_st.cur_reflector, sizeof(s_st.cur_reflector), "%s", reflector);
    s_st.cur_module = module;
    s_st.cur_proto = proto;
    s_st.scanning = scanning;
    s_st.scan_idx = idx;
    UNLOCK();
}

void status_set_scan_hold(bool hold)
{
    LOCK();
    s_st.scan_hold = hold;
    UNLOCK();
}

void scan_get(scan_cfg_t *out)
{
    LOCK();
    *out = s_scan;
    UNLOCK();
}

bool scan_set(const scan_cfg_t *in, bool save)
{
    LOCK();
    s_scan = *in;
    s_gen++;
    UNLOCK();
    return save ? scan_cfg_save(in) : true;
}

void status_rx_start(const char *my, const char *suffix, const char *ur, const char *rpt1)
{
    LOCK();
    s_st.rx_active = true;
    snprintf(s_st.rx_my, sizeof(s_st.rx_my), "%s", my);
    snprintf(s_st.rx_suffix, sizeof(s_st.rx_suffix), "%s", suffix);
    snprintf(s_st.rx_ur, sizeof(s_st.rx_ur), "%s", ur);
    snprintf(s_st.rx_rpt1, sizeof(s_st.rx_rpt1), "%s", rpt1);
    s_st.rx_msg[0] = '\0';
    s_st.rx_dbfs = -90.0f;
    s_st.rx_start_us = esp_timer_get_time();
    s_st.calls++;
    UNLOCK();
}

void status_rx_message(const char *msg)
{
    LOCK();
    snprintf(s_st.rx_msg, sizeof(s_st.rx_msg), "%s", msg);
    UNLOCK();
}

void status_rx_level(float dbfs)
{
    LOCK();
    s_st.rx_dbfs = dbfs;
    UNLOCK();
}

void status_rx_end(void)
{
    LOCK();
    if (s_st.rx_active) {
        s_st.rx_active = false;
        snprintf(s_st.last_my, sizeof(s_st.last_my), "%s", s_st.rx_my);
        s_st.last_end_us = esp_timer_get_time();
    }
    s_st.rx_dbfs = -90.0f;
    UNLOCK();
}

void status_tx_start(void)
{
    LOCK();
    s_st.tx_active = true;
    s_st.tx_start_us = esp_timer_get_time();
    s_st.tx_note[0] = '\0';
    s_st.tx_count++;
    UNLOCK();
}

void status_tx_end(void)
{
    LOCK();
    s_st.tx_active = false;
    UNLOCK();
}

void status_mic_level(float dbfs)
{
    LOCK();
    s_st.mic_dbfs = dbfs;
    UNLOCK();
}

void status_tx_note(const char *note)
{
    LOCK();
    snprintf(s_st.tx_note, sizeof(s_st.tx_note), "%s", note);
    s_st.tx_note_us = esp_timer_get_time();
    UNLOCK();
}

void status_add_lost(uint32_t n)
{
    LOCK();
    s_st.lost_frames += n;
    UNLOCK();
}

void status_add_underrun(void)
{
    LOCK();
    s_st.underruns++;
    UNLOCK();
}

void status_set_muted(bool m)
{
    LOCK();
    s_st.muted = m;
    UNLOCK();
}

bool status_muted(void)
{
    LOCK();
    bool m = s_st.muted;
    UNLOCK();
    return m;
}

void cfg_get(radio_cfg_t *out)
{
    LOCK();
    *out = s_cfg;
    UNLOCK();
}

bool cfg_set(const radio_cfg_t *in, bool save)
{
    LOCK();
    s_cfg = *in;
    s_gen++;
    UNLOCK();
    return save ? radio_cfg_save(in) : true;
}

uint32_t cfg_generation(void)
{
    LOCK();
    uint32_t g = s_gen;
    UNLOCK();
    return g;
}

void cfg_request_relink(void)
{
    LOCK();
    s_gen++;
    UNLOCK();
}

int cfg_volume(void)
{
    LOCK();
    int v = s_cfg.volume;
    UNLOCK();
    return v;
}

void cfg_set_volume(int v, bool save)
{
    if (v < 0) {
        v = 0;
    }
    if (v > VOLUME_MAX) {
        v = VOLUME_MAX;
    }
    radio_cfg_t c;
    LOCK();
    s_cfg.volume = (uint8_t)v;           /* no generation change: the link stays up */
    c = s_cfg;
    UNLOCK();
    if (save) {
        radio_cfg_save(&c);
    }
}

const char *link_state_name(link_state_t s)
{
    switch (s) {
    case LINK_NO_WIFI:    return "NO WIFI";
    case LINK_NO_CALL:    return "NO CALLSIGN";
    case LINK_RESOLVING:  return "DNS...";
    case LINK_CONNECTING: return "LINKING...";
    case LINK_UP:         return "LINKED";
    case LINK_REFUSED:    return "REFUSED";
    }
    return "?";
}
