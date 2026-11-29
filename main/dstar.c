#include "dstar.h"

#include <ctype.h>
#include <string.h>

const uint8_t DSTAR_SYNC[3] = { 0x55, 0x2D, 0x16 };
const uint8_t DSTAR_END_FRAME[DSTAR_FRAME_LEN] = {
    0x55, 0x55, 0x55, 0x55, 0xC8, 0x7A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};
const uint8_t DSTAR_SILENCE_AMBE[DSTAR_AMBE_LEN] = {
    0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8
};

/* Slow data is XORed with this pattern (every frame except the sync frame). */
static const uint8_t SCRAMBLE[3] = { 0x70, 0x4F, 0x93 };
#define SD_TYPE_MSG  0x40     /* block type: short message, low nibble = part 0..3 */
#define SD_FILLER    0x66

void dstar_set_field(char *field, size_t n, const char *s)
{
    size_t i = 0;
    for (; s && s[i] && i < n; ++i) {
        field[i] = (char)toupper((unsigned char)s[i]);
    }
    for (; i < n; ++i) {
        field[i] = ' ';
    }
}

void dstar_get_field(char *out, const char *field, size_t n)
{
    while (n > 0 && (field[n - 1] == ' ' || field[n - 1] == '\0')) {
        --n;
    }
    memcpy(out, field, n);
    out[n] = '\0';
}

void dstar_header_pack(const dstar_header_t *h, uint8_t out[DSTAR_HEADER_LEN])
{
    memcpy(out, h->flag, 3);
    memcpy(out + 3, h->rpt2, DSTAR_CALL_LEN);
    memcpy(out + 11, h->rpt1, DSTAR_CALL_LEN);
    memcpy(out + 19, h->ur, DSTAR_CALL_LEN);
    memcpy(out + 27, h->my, DSTAR_CALL_LEN);
    memcpy(out + 35, h->suffix, DSTAR_SUFFIX_LEN);
}

void dstar_header_unpack(const uint8_t in[DSTAR_HEADER_LEN], dstar_header_t *h)
{
    memcpy(h->flag, in, 3);
    memcpy(h->rpt2, in + 3, DSTAR_CALL_LEN);
    memcpy(h->rpt1, in + 11, DSTAR_CALL_LEN);
    memcpy(h->ur, in + 19, DSTAR_CALL_LEN);
    memcpy(h->my, in + 27, DSTAR_CALL_LEN);
    memcpy(h->suffix, in + 35, DSTAR_SUFFIX_LEN);
}

uint16_t dstar_crc(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0x8408) : (uint16_t)(crc >> 1);
        }
    }
    return (uint16_t)~crc;
}

void dstar_tx_init(dstar_tx_t *tx, const char *message)
{
    tx->seq = 0;
    dstar_set_field(tx->msg, DSTAR_MSG_LEN, "");
    tx->has_msg = false;
    if (message && message[0]) {
        /* Keep the case of the message (dstar_set_field upper-cases callsigns). */
        size_t i = 0;
        for (; message[i] && i < DSTAR_MSG_LEN; ++i) {
            tx->msg[i] = message[i];
        }
        tx->has_msg = true;
    }
}

unsigned dstar_tx_frame(dstar_tx_t *tx, const uint8_t ambe[DSTAR_AMBE_LEN], uint8_t out[DSTAR_FRAME_LEN])
{
    unsigned seq = tx->seq;
    memcpy(out, ambe, DSTAR_AMBE_LEN);
    uint8_t *sd = out + DSTAR_AMBE_LEN;

    if (seq == 0) {
        memcpy(sd, DSTAR_SYNC, 3);                   /* the sync pattern is not scrambled */
    } else {
        uint8_t raw[3] = { SD_FILLER, SD_FILLER, SD_FILLER };
        if (tx->has_msg && seq <= 8) {
            /* Frames 1..8: four 6-byte blocks "4n c c c c c", each over two frames. */
            unsigned part = (seq - 1) / 2;
            const char *c = tx->msg + part * 5;
            if (seq & 1) {
                raw[0] = (uint8_t)(SD_TYPE_MSG | part);
                raw[1] = (uint8_t)c[0];
                raw[2] = (uint8_t)c[1];
            } else {
                raw[0] = (uint8_t)c[2];
                raw[1] = (uint8_t)c[3];
                raw[2] = (uint8_t)c[4];
            }
        }
        for (int i = 0; i < 3; ++i) {
            sd[i] = raw[i] ^ SCRAMBLE[i];
        }
    }
    tx->seq = (seq + 1) % DSTAR_SUPERFRAME;
    return seq;
}

void dstar_rx_init(dstar_rx_t *rx)
{
    memset(rx, 0, sizeof(*rx));
    memset(rx->msg, ' ', sizeof(rx->msg));
}

bool dstar_rx_frame(dstar_rx_t *rx, const uint8_t frame[DSTAR_FRAME_LEN])
{
    const uint8_t *sd = frame + DSTAR_AMBE_LEN;
    if (memcmp(sd, DSTAR_SYNC, 3) == 0) {
        rx->have_sync = true;
        rx->pos = 1;
        rx->half_valid = false;
        return false;
    }
    if (!rx->have_sync) {
        return false;                               /* block boundaries unknown until the first sync */
    }
    uint8_t raw[3];
    for (int i = 0; i < 3; ++i) {
        raw[i] = sd[i] ^ SCRAMBLE[i];
    }
    bool complete = false;
    if (rx->pos & 1) {
        memcpy(rx->half, raw, 3);
        rx->half_valid = true;
    } else if (rx->half_valid) {
        rx->half_valid = false;
        uint8_t type = rx->half[0];
        if ((type & 0xF0) == SD_TYPE_MSG && (type & 0x0F) < 4) {
            unsigned part = type & 0x0F;
            char *c = rx->msg + part * 5;
            c[0] = (char)rx->half[1];
            c[1] = (char)rx->half[2];
            c[2] = (char)raw[0];
            c[3] = (char)raw[1];
            c[4] = (char)raw[2];
            bool was_complete = rx->msg_parts == 0x0F;
            rx->msg_parts |= (uint8_t)(1u << part);
            complete = !was_complete && rx->msg_parts == 0x0F;
        }
    }
    rx->pos++;
    return complete;
}

void dstar_rx_message(const dstar_rx_t *rx, char *out)
{
    dstar_get_field(out, rx->msg, DSTAR_MSG_LEN);
}

bool dstar_is_end_frame(const uint8_t frame[DSTAR_FRAME_LEN])
{
    return memcmp(frame, DSTAR_END_FRAME, 6) == 0;   /* 55 55 55 55 C8 7A; the rest is not significant */
}
