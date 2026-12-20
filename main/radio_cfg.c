#include "radio_cfg.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "cfg_parse.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "cfg";

#define NS          "xlxradio"
#define KEY         "cfg"
#define CFG_VERSION 1u

typedef struct {
    uint32_t version;
    radio_cfg_t cfg;
} stored_t;

void radio_cfg_defaults(radio_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    cfg_set_defaults(&c->net);
    strcpy(c->net.hostname, "xlx-radio");
    c->mymod = 'D';
    strcpy(c->callsign, NOCALL);   /* works out of the box; `call JA1ABC` to use your own */
    snprintf(c->reflector, sizeof(c->reflector), "%s", CONFIG_XR_DEF_REFLECTOR);
    c->module = (char)toupper((unsigned char)CONFIG_XR_DEF_MODULE[0]);
    snprintf(c->host, sizeof(c->host), "%s", CONFIG_XR_DEF_HOST);
    c->proto = REFL_DEXTRA;
    c->port = 0;
    c->volume = VOLUME_UNITY;
}

bool radio_cfg_is_nocall(const char *s)
{
    return !strcmp(s, NOCALL);
}

bool radio_cfg_valid_callsign(const char *s)
{
    if (radio_cfg_is_nocall(s)) {
        return true;
    }
    size_t n = strlen(s);
    bool digit = false;
    if (n < 3 || n > 8) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        if (isdigit((unsigned char)s[i])) {
            digit = true;
        } else if (!isalpha((unsigned char)s[i])) {
            return false;
        }
    }
    return digit;
}

bool radio_cfg_valid_reflector(const char *s)
{
    size_t n = strlen(s);
    if (n < 3 || n > 8) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        if (!isalnum((unsigned char)s[i])) {
            return false;
        }
    }
    return true;
}

static bool valid(const radio_cfg_t *c)
{
    if (!cfg_validate(&c->net)) {
        return false;
    }
    if (!memchr(c->callsign, 0, sizeof(c->callsign)) || !memchr(c->reflector, 0, sizeof(c->reflector)) ||
        !memchr(c->host, 0, sizeof(c->host))) {
        return false;
    }
    if (c->callsign[0] && !radio_cfg_valid_callsign(c->callsign)) {
        return false;
    }
    if (!radio_cfg_valid_reflector(c->reflector) || !isalpha((unsigned char)c->module) ||
        !isalpha((unsigned char)c->mymod) || !c->host[0]) {
        return false;
    }
    return (c->proto == REFL_DEXTRA || c->proto == REFL_DCS) && c->volume <= VOLUME_MAX;
}

uint16_t radio_cfg_port(const radio_cfg_t *c)
{
    return c->port ? c->port : refl_default_port((refl_proto_t)c->proto);
}

void radio_cfg_to_refl(const radio_cfg_t *c, refl_cfg_t *r)
{
    memset(r, 0, sizeof(*r));
    r->proto = (refl_proto_t)c->proto;
    snprintf(r->mycall, sizeof(r->mycall), "%s", c->callsign);
    r->mymod = radio_cfg_is_nocall(c->callsign) ? NOCALL_MODULE : c->mymod;
    snprintf(r->reflector, sizeof(r->reflector), "%s", c->reflector);
    r->module = c->module;
}

bool radio_cfg_init(void)
{
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition needs erasing (%s)", esp_err_to_name(e));
        nvs_flash_erase();
        e = nvs_flash_init();
    }
    return e == ESP_OK;
}

bool radio_cfg_load(radio_cfg_t *c)
{
    radio_cfg_defaults(c);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    static stored_t s;
    size_t len = sizeof(s);
    esp_err_t e = nvs_get_blob(h, KEY, &s, &len);
    nvs_close(h);
    if (e != ESP_OK || len != sizeof(s) || s.version != CFG_VERSION) {
        return false;
    }
    if (!valid(&s.cfg)) {
        ESP_LOGW(TAG, "stored settings are invalid, using defaults");
        return false;
    }
    *c = s.cfg;
    return true;
}

bool radio_cfg_save(const radio_cfg_t *c)
{
    static stored_t s;
    memset(&s, 0, sizeof(s));
    s.version = CFG_VERSION;
    s.cfg = *c;
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, KEY, &s, sizeof(s));
        if (e == ESP_OK) {
            e = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "save failed: %s", esp_err_to_name(e));
    }
    return e == ESP_OK;
}

void scan_cfg_defaults(scan_cfg_t *s)
{
    memset(s, 0, sizeof(*s));
    s->dwell_ms = 1000;
    s->hang_s = 5;
}

bool scan_cfg_load(scan_cfg_t *s)
{
    scan_cfg_defaults(s);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    static scan_cfg_t t;
    size_t len = sizeof(t);
    esp_err_t e = nvs_get_blob(h, "scan", &t, &len);
    nvs_close(h);
    if (e != ESP_OK || len != sizeof(t) || t.n > SCAN_MAX || t.dwell_ms < 300 || t.hang_s > 600) {
        return false;
    }
    for (int i = 0; i < t.n; ++i) {
        const scan_chan_t *c = &t.ch[i];
        if (!memchr(c->reflector, 0, sizeof(c->reflector)) || !memchr(c->host, 0, sizeof(c->host)) ||
            !radio_cfg_valid_reflector(c->reflector) || !isalpha((unsigned char)c->module) || !c->host[0] ||
            (c->proto != REFL_DEXTRA && c->proto != REFL_DCS)) {
            return false;
        }
    }
    *s = t;
    return true;
}

bool scan_cfg_save(const scan_cfg_t *s)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, "scan", s, sizeof(*s));
        if (e == ESP_OK) {
            e = nvs_commit(h);
        }
        nvs_close(h);
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "scan save failed: %s", esp_err_to_name(e));
    }
    return e == ESP_OK;
}

bool wifi2_load(wifi2_cfg_t *w)
{
    memset(w, 0, sizeof(*w));
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    wifi2_cfg_t t;
    size_t len = sizeof(t);
    esp_err_t e = nvs_get_blob(h, "wifi2", &t, &len);
    nvs_close(h);
    if (e != ESP_OK || len != sizeof(t) || !memchr(t.ssid, 0, sizeof(t.ssid)) || !memchr(t.pass, 0, sizeof(t.pass))) {
        return false;
    }
    *w = t;
    return true;
}

bool wifi2_save(const wifi2_cfg_t *w)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, "wifi2", w, sizeof(*w));
        if (e == ESP_OK) {
            e = nvs_commit(h);
        }
        nvs_close(h);
    }
    return e == ESP_OK;
}

bool radio_cfg_erase(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t e = nvs_erase_all(h);
    if (e == ESP_OK) {
        e = nvs_commit(h);
    }
    nvs_close(h);
    return e == ESP_OK;
}
