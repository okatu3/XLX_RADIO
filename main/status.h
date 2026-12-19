#pragma once
/* State shared between the tasks (link, player, UI, console). All access goes through these functions. */
#include <stdbool.h>
#include <stdint.h>
#include "radio_cfg.h"

typedef enum {
    LINK_NO_WIFI,       /* waiting for Wi-Fi / an IP address */
    LINK_NO_CALL,       /* no callsign set: we do not link */
    LINK_RESOLVING,     /* looking up the host name */
    LINK_CONNECTING,    /* link request sent, waiting for ACK */
    LINK_UP,            /* linked: receiving */
    LINK_REFUSED,       /* NAK from the reflector */
} link_state_t;

typedef struct {
    link_state_t link;
    bool rx_active;               /* a call is being received */
    char rx_my[9];                /* MY callsign of the current (or last) call */
    char rx_suffix[5];
    char rx_ur[9];
    char rx_rpt1[9];
    char rx_msg[21];              /* slow data message */
    int64_t rx_start_us;
    float rx_dbfs;                /* level of the audio being played */
    char last_my[9];              /* last heard */
    int64_t last_end_us;
    uint32_t calls;               /* calls heard since boot */
    uint32_t lost_frames;         /* frames missing in the stream (packet loss), since boot */
    uint32_t underruns;           /* times the jitter buffer ran empty during a call */
    bool muted;
    char cur_reflector[9];        /* the channel the link task is on now (the scan channel while scanning) */
    char cur_module;
    uint8_t cur_proto;
    bool scanning;                /* scan is on */
    bool scan_hold;               /* scan stopped here: a call is heard (or was, within the hang time) */
    int scan_idx;                 /* 0-based channel number while scanning */
    bool tx_active;               /* we are transmitting (PTT held) */
    int64_t tx_start_us;
    float mic_dbfs;               /* microphone level after the gain (updated also when not transmitting) */
    char tx_note[22];             /* why PTT did nothing ("NO CALLSIGN", "BUSY", ...), shown for a few seconds */
    int64_t tx_note_us;
    uint32_t tx_count;            /* transmissions since boot */
    char addr[16];                /* reflector address the host name resolved to ("" = not yet) */
    uint16_t port;
} radio_status_t;

void status_init(const radio_cfg_t *cfg);

/* Status snapshot / update. */
void status_get(radio_status_t *out);
void status_set_link(link_state_t s);
void status_set_addr(const char *ip, uint16_t port);
void status_set_target(const char *reflector, char module, uint8_t proto, bool scanning, int idx);
void status_set_scan_hold(bool hold);
void status_rx_start(const char *my, const char *suffix, const char *ur, const char *rpt1);
void status_rx_message(const char *msg);
void status_rx_level(float dbfs);
void status_rx_end(void);
void status_add_lost(uint32_t n);
void status_add_underrun(void);
void status_set_muted(bool m);
void status_tx_start(void);
void status_tx_end(void);
void status_mic_level(float dbfs);
void status_tx_note(const char *note);
bool status_muted(void);

/* Settings in use. cfg_set() stores a new copy (and saves it to NVS when save is true); the generation number
 * lets the link task notice that the reflector settings changed and link again. */
void cfg_get(radio_cfg_t *out);
bool cfg_set(const radio_cfg_t *in, bool save);
uint32_t cfg_generation(void);
/* Scan list and on/off (changes also bump the generation, so the link task follows at once). */
void scan_get(scan_cfg_t *out);
bool scan_set(const scan_cfg_t *in, bool save);
int cfg_volume(void);
void cfg_set_volume(int v, bool save);
/* Asks the link task to unlink and link again (same settings). */
void cfg_request_relink(void);

const char *link_state_name(link_state_t s);
