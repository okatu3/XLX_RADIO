#pragma once
/* Reflector link packets (DExtra for XRF/XLX on UDP 30001, DCS for DCS/XLX on UDP 30051), formats as in xlxd
 * (LX3JL) and as received from XRF080 / XLX745. Pure functions: no sockets here. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dstar.h"

typedef enum { REFL_DEXTRA, REFL_DCS } refl_proto_t;

typedef struct {
    refl_proto_t proto;
    char mycall[9];          /* e.g. "JG4VMJ" */
    char mymod;              /* our module letter, e.g. 'D' */
    char reflector[9];       /* e.g. "XLX745" */
    char module;             /* reflector module, e.g. 'P' */
} refl_cfg_t;

#define REFL_MAX_PKT 600

uint16_t refl_default_port(refl_proto_t p);

/* Link control. Each returns the packet length written to out. */
size_t refl_connect(const refl_cfg_t *c, uint8_t out[REFL_MAX_PKT]);
size_t refl_keepalive(const refl_cfg_t *c, uint8_t out[REFL_MAX_PKT]);
size_t refl_disconnect(const refl_cfg_t *c, uint8_t out[REFL_MAX_PKT]);

typedef enum { RP_NONE, RP_ACK, RP_NAK, RP_HEADER, RP_VOICE } refl_kind_t;

typedef struct {
    refl_kind_t kind;
    uint16_t sid;                    /* stream id */
    uint8_t header[DSTAR_HEADER_LEN];/* RP_HEADER, and every DCS voice packet */
    bool has_header;
    unsigned seq;                    /* RP_VOICE: 0..20 */
    bool end;                        /* RP_VOICE: last frame */
    uint8_t frame[DSTAR_FRAME_LEN];  /* RP_VOICE */
} refl_pkt_t;

/* Classifies a received datagram. Keepalives and unknown packets give RP_NONE. */
refl_pkt_t refl_parse(const refl_cfg_t *c, const uint8_t *p, size_t n);

/* Our transmission. `h` is the D-STAR header (RPT1/RPT2/UR/MY/suffix); `counter` counts frames from 0 for DCS. */
size_t refl_tx_header(const refl_cfg_t *c, uint16_t sid, const dstar_header_t *h, uint8_t out[REFL_MAX_PKT]);
size_t refl_tx_voice(const refl_cfg_t *c, uint16_t sid, const dstar_header_t *h, unsigned seq, bool end,
                     const uint8_t frame[DSTAR_FRAME_LEN], uint32_t counter, const char *msg20,
                     uint8_t out[REFL_MAX_PKT]);

/* Header for a dongle-style station on a reflector: RPT1 = MYCALL + our module, RPT2 = reflector + module. */
void refl_make_header(const refl_cfg_t *c, const char *ur, const char *suffix, dstar_header_t *h);
