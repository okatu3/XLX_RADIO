#include "refl.h"

#include <ctype.h>
#include <string.h>

static const uint8_t DSVT_HDR[12] = { 'D', 'S', 'V', 'T', 0x10, 0, 0, 0, 0x20, 0, 1, 2 };
static const uint8_t DSVT_VOICE[12] = { 'D', 'S', 'V', 'T', 0x20, 0, 0, 0, 0x20, 0, 1, 2 };
/* Last-frame payload as xlxd sends it on DExtra/DCS. */
static const uint8_t NET_END[DSTAR_FRAME_LEN] = { 0x55, 0xC8, 0x7A, 0, 0, 0, 0, 0, 0, 0x25, 0x1A, 0xC6 };

static void pad(uint8_t *dst, const char *s, size_t n)
{
    size_t i = 0;
    for (; s && s[i] && i < n; ++i) {
        dst[i] = (uint8_t)toupper((unsigned char)s[i]);
    }
    for (; i < n; ++i) {
        dst[i] = ' ';
    }
}

static uint8_t up(char c)
{
    return (uint8_t)toupper((unsigned char)c);
}

uint16_t refl_default_port(refl_proto_t p)
{
    return p == REFL_DCS ? 30051 : 30001;
}

size_t refl_connect(const refl_cfg_t *c, uint8_t out[REFL_MAX_PKT])
{
    if (c->proto == REFL_DEXTRA) {
        /* callsign(8) + our module + reflector module + revision 0 */
        pad(out, c->mycall, 8);
        out[8] = up(c->mymod);
        out[9] = up(c->module);
        out[10] = 0;
        return 11;
    }
    /* DCS: callsign(7) + module, module, reflector module, 0, reflector(7) + module, HTML, zero padded to 519 */
    static const char html[] = "<table border=\"0\" width=\"95%\"><tr><td>dstar_pc</td></tr></table>";
    memset(out, 0, 519);
    pad(out, c->mycall, 7);
    out[7] = up(c->mymod);
    out[8] = up(c->mymod);
    out[9] = up(c->module);
    out[10] = 0;
    pad(out + 11, c->reflector, 7);
    out[18] = up(c->module);
    memcpy(out + 19, html, sizeof(html) - 1);
    return 519;
}

size_t refl_keepalive(const refl_cfg_t *c, uint8_t out[REFL_MAX_PKT])
{
    if (c->proto == REFL_DEXTRA) {
        pad(out, c->mycall, 8);
        out[8] = 0;
        return 9;
    }
    pad(out, c->mycall, 7);
    out[7] = up(c->mymod);
    out[8] = 0;
    pad(out + 9, c->reflector, 7);
    out[16] = up(c->module);
    return 17;
}

size_t refl_disconnect(const refl_cfg_t *c, uint8_t out[REFL_MAX_PKT])
{
    if (c->proto == REFL_DEXTRA) {
        pad(out, c->mycall, 8);
    } else {
        pad(out, c->mycall, 7);
        out[7] = up(c->mymod);
    }
    out[8] = up(c->mymod);
    out[9] = ' ';
    out[10] = 0;
    return 11;
}

refl_pkt_t refl_parse(const refl_cfg_t *c, const uint8_t *p, size_t n)
{
    refl_pkt_t r;
    memset(&r, 0, sizeof(r));
    if (n == 14 && memcmp(p + 10, "ACK", 3) == 0) {
        r.kind = RP_ACK;
    } else if (n == 14 && memcmp(p + 10, "NAK", 3) == 0) {
        r.kind = RP_NAK;
    } else if (c->proto == REFL_DEXTRA && n == 56 && memcmp(p, "DSVT", 4) == 0 && p[4] == 0x10) {
        r.kind = RP_HEADER;
        r.sid = (uint16_t)(p[12] | (p[13] << 8));
        memcpy(r.header, p + 15, DSTAR_HEADER_LEN);
        r.has_header = true;
    } else if (c->proto == REFL_DEXTRA && n == 27 && memcmp(p, "DSVT", 4) == 0 && p[4] == 0x20) {
        r.kind = RP_VOICE;
        r.sid = (uint16_t)(p[12] | (p[13] << 8));
        r.seq = p[14] & 0x1F;
        r.end = (p[14] & 0x40) != 0;
        memcpy(r.frame, p + 15, DSTAR_FRAME_LEN);
    } else if (c->proto == REFL_DCS && n >= 100 && memcmp(p, "0001", 4) == 0) {
        r.kind = RP_VOICE;                 /* every DCS packet carries the header too */
        memcpy(r.header, p + 4, DSTAR_HEADER_LEN);
        r.has_header = true;
        r.sid = (uint16_t)(p[43] | (p[44] << 8));
        r.seq = p[45] & 0x1F;
        r.end = (p[45] & 0x40) != 0;
        memcpy(r.frame, p + 46, DSTAR_FRAME_LEN);
    }
    return r;
}

void refl_make_header(const refl_cfg_t *c, const char *ur, const char *suffix, dstar_header_t *h)
{
    memset(h->flag, 0, 3);
    /* RPT1 = our station + module, RPT2 = reflector + module (as XRF080/XLX745 showed: RPT1=PA7LIM A, RPT2=XRF080 B) */
    dstar_set_field(h->rpt1, 8, c->mycall);    /* the module letter goes to position 8 */
    h->rpt1[7] = (char)up(c->mymod);
    dstar_set_field(h->rpt2, 8, c->reflector);
    h->rpt2[7] = (char)up(c->module);
    dstar_set_field(h->ur, 8, ur && ur[0] ? ur : "CQCQCQ");
    dstar_set_field(h->my, 8, c->mycall);
    dstar_set_field(h->suffix, 4, suffix ? suffix : "");
}

size_t refl_tx_header(const refl_cfg_t *c, uint16_t sid, const dstar_header_t *h, uint8_t out[REFL_MAX_PKT])
{
    if (c->proto != REFL_DEXTRA) {
        return 0;                          /* DCS sends the header inside every voice packet */
    }
    memcpy(out, DSVT_HDR, 12);
    out[12] = (uint8_t)sid;
    out[13] = (uint8_t)(sid >> 8);
    out[14] = 0x80;
    dstar_header_pack(h, out + 15);
    uint16_t crc = dstar_crc(out + 15, DSTAR_HEADER_LEN);
    out[15 + DSTAR_HEADER_LEN] = (uint8_t)crc;
    out[16 + DSTAR_HEADER_LEN] = (uint8_t)(crc >> 8);
    return 56;
}

size_t refl_tx_voice(const refl_cfg_t *c, uint16_t sid, const dstar_header_t *h, unsigned seq, bool end,
                     const uint8_t frame[DSTAR_FRAME_LEN], uint32_t counter, const char *msg20,
                     uint8_t out[REFL_MAX_PKT])
{
    const uint8_t *f = end ? NET_END : frame;
    uint8_t s = (uint8_t)((seq % DSTAR_SUPERFRAME) | (end ? 0x40 : 0));
    if (c->proto == REFL_DEXTRA) {
        memcpy(out, DSVT_VOICE, 12);
        out[12] = (uint8_t)sid;
        out[13] = (uint8_t)(sid >> 8);
        out[14] = s;
        memcpy(out + 15, f, DSTAR_FRAME_LEN);
        return 27;
    }
    /* DCS: "0001", header (39, no CRC), sid, seq, frame, 24-bit packet counter, 0x01, text block */
    memset(out, 0, 100);
    memcpy(out, "0001", 4);
    dstar_header_pack(h, out + 4);
    out[43] = (uint8_t)sid;
    out[44] = (uint8_t)(sid >> 8);
    out[45] = s;
    memcpy(out + 46, f, DSTAR_FRAME_LEN);
    out[58] = (uint8_t)counter;
    out[59] = (uint8_t)(counter >> 8);
    out[60] = (uint8_t)(counter >> 16);
    out[61] = 0x01;
    out[63] = 0x21;                        /* as xlxd writes it: separator, then the 20-character text */
    for (int i = 0; i < 20; ++i) {
        out[64 + i] = (uint8_t)(msg20 && msg20[i] ? msg20[i] : ' ');
        if (msg20 && !msg20[i]) {
            msg20 = NULL;
        }
    }
    return 100;
}
