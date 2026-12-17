#pragma once
/* Settings of the radio, kept in NVS (namespace "xlxradio"). */
#include <stdbool.h>
#include <stdint.h>
#include "app_config.h"     /* Wi-Fi part (main/app_config.h), validated by main/cfg_parse.c */
#include "refl.h"

#include "sdkconfig.h"

#define RCFG_HOST_MAX 63

/* Edition: SIMPLE (one channel) or SCAN (adds the channel scan). Chosen in menuconfig, "XLX radio" -> "Edition". */
#ifdef CONFIG_XR_EDITION_SCAN
#define XR_HAVE_SCAN 1
#define XR_EDITION   "SCAN"
#else
#define XR_HAVE_SCAN 0
#define XR_EDITION   "SIMPLE"
#endif

typedef struct {
    app_config_t net;                 /* SSID, password, DHCP or static IP, hostname */
    char callsign[9];                 /* our callsign for the link packets, e.g. "JA1ABC" ("" = not set) */
    char mymod;                       /* our module letter in the link packets (default 'D') */
    char reflector[9];                /* e.g. "XLX080" */
    char module;                      /* reflector module, e.g. 'B' */
    char host[RCFG_HOST_MAX + 1];     /* IP address or DNS name */
    uint8_t proto;                    /* refl_proto_t: REFL_DEXTRA or REFL_DCS */
    uint16_t port;                    /* 0 = protocol default (30001 / 30051) */
    uint8_t volume;                   /* 0 (mute) .. 20; 14 = 0 dB */
} radio_cfg_t;

#define VOLUME_MAX   20
#define VOLUME_UNITY 14

void radio_cfg_defaults(radio_cfg_t *c);
bool radio_cfg_init(void);                       /* NVS flash init */
bool radio_cfg_load(radio_cfg_t *c);             /* false = nothing valid stored (c holds the defaults) */
bool radio_cfg_save(const radio_cfg_t *c);
bool radio_cfg_erase(void);

/* Validation helpers for the console. */
#define NOCALL "NOCALL"   /* no callsign: listen only (links as "NOCALL R") */
#define NOCALL_MODULE 'R'
bool radio_cfg_valid_callsign(const char *s);    /* 3..8 chars, letters and digits, at least one digit; or NOCALL */
bool radio_cfg_is_nocall(const char *s);
bool radio_cfg_valid_reflector(const char *s);   /* XLXnnn, XRFnnn, DCSnnn, REFnnn or any 3..8 letters/digits */
uint16_t radio_cfg_port(const radio_cfg_t *c);   /* the UDP port actually used */

/* Scan: a list of channels (reflector + module) visited in turn; the radio stays on a channel while a call is
 * heard there and for a few seconds after it. Stored apart from radio_cfg_t (NVS key "scan"). */
#define SCAN_MAX 12

typedef struct {
    char reflector[9];
    char module;
    uint8_t proto;                    /* refl_proto_t */
    uint16_t port;                    /* 0 = protocol default */
    char host[RCFG_HOST_MAX + 1];
} scan_chan_t;

typedef struct {
    bool on;
    uint8_t n;
    uint16_t dwell_ms;                /* time on each channel while nothing is heard (default 1000) */
    uint16_t hang_s;                  /* stay this long after a call ended (default 5) */
    scan_chan_t ch[SCAN_MAX];
} scan_cfg_t;

void scan_cfg_defaults(scan_cfg_t *s);
bool scan_cfg_load(scan_cfg_t *s);
bool scan_cfg_save(const scan_cfg_t *s);

/* Copy of the settings the link task uses (filled from the current settings). */
/* Backup Wi-Fi network (NVS key "wifi2"), used when the main one cannot be reached. ssid "" = none. */
typedef struct {
    char ssid[CFG_SSID_MAX + 1];
    char pass[CFG_PASS_MAX + 1];
} wifi2_cfg_t;
bool wifi2_load(wifi2_cfg_t *w);
bool wifi2_save(const wifi2_cfg_t *w);

void radio_cfg_to_refl(const radio_cfg_t *c, refl_cfg_t *r);
