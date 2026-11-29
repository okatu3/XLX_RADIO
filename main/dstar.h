#pragma once
/* D-STAR framing used by the virtual radio: radio header + CRC, the 12-byte voice frame
 * (9 bytes AMBE + 3 bytes slow data), the 21-frame superframe with its sync pattern, the
 * scrambled slow-data short message and the end pattern. Portable C, no platform code. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DSTAR_CALL_LEN     8
#define DSTAR_SUFFIX_LEN   4
#define DSTAR_HEADER_LEN   39     /* flags(3) RPT2 RPT1 UR MY (8 each) suffix(4), radio (ITAP) byte order */
#define DSTAR_AMBE_LEN     9
#define DSTAR_FRAME_LEN    12     /* AMBE + 3 bytes slow data */
#define DSTAR_SUPERFRAME   21     /* frames per superframe; frame 0 carries the sync pattern */
#define DSTAR_MSG_LEN      20

extern const uint8_t DSTAR_SYNC[3];                 /* 55 2D 16 */
extern const uint8_t DSTAR_END_FRAME[DSTAR_FRAME_LEN];
extern const uint8_t DSTAR_SILENCE_AMBE[DSTAR_AMBE_LEN];

/* Callsigns are kept as fixed 8/4-character fields padded with spaces (not NUL terminated). */
typedef struct {
    uint8_t flag[3];
    char rpt2[DSTAR_CALL_LEN];
    char rpt1[DSTAR_CALL_LEN];
    char ur[DSTAR_CALL_LEN];
    char my[DSTAR_CALL_LEN];
    char suffix[DSTAR_SUFFIX_LEN];
} dstar_header_t;

/* Copies a C string into a space-padded field (upper-cased, truncated to n). */
void dstar_set_field(char *field, size_t n, const char *s);
/* Copies a space-padded field into a NUL-terminated string without the trailing spaces (out >= n + 1). */
void dstar_get_field(char *out, const char *field, size_t n);

/* Header <-> the 39 bytes on the ITAP link. */
void dstar_header_pack(const dstar_header_t *h, uint8_t out[DSTAR_HEADER_LEN]);
void dstar_header_unpack(const uint8_t in[DSTAR_HEADER_LEN], dstar_header_t *h);

/* D-STAR header checksum (CRC-CCITT, reflected, init 0xFFFF, inverted); out[0] = low byte. */
uint16_t dstar_crc(const uint8_t *data, size_t len);

/* Transmit side: assigns the superframe position and the slow data of each frame. */
typedef struct {
    unsigned seq;                 /* 0..20 position of the next frame */
    char msg[DSTAR_MSG_LEN];      /* short message, space padded; all spaces = none */
    bool has_msg;
} dstar_tx_t;

void dstar_tx_init(dstar_tx_t *tx, const char *message);   /* message may be NULL / "" */
/* Builds the next 12-byte frame from 9 AMBE bytes; returns its sequence number (0..20). */
unsigned dstar_tx_frame(dstar_tx_t *tx, const uint8_t ambe[DSTAR_AMBE_LEN], uint8_t out[DSTAR_FRAME_LEN]);

/* Receive side: collects the short message from the slow data. */
typedef struct {
    bool have_sync;               /* a sync frame has been seen: positions are known */
    unsigned pos;                 /* position (1..20) of the next frame after the last sync */
    uint8_t half[3];              /* first half of a 6-byte slow data block */
    bool half_valid;
    char msg[DSTAR_MSG_LEN];
    uint8_t msg_parts;            /* bit n = 5-character part n received */
} dstar_rx_t;

void dstar_rx_init(dstar_rx_t *rx);
/* Feeds one received 12-byte frame. Returns true when the whole 20-character message is complete. */
bool dstar_rx_frame(dstar_rx_t *rx, const uint8_t frame[DSTAR_FRAME_LEN]);
/* The message received so far (NUL terminated, trailing spaces removed; out >= 21 bytes). */
void dstar_rx_message(const dstar_rx_t *rx, char *out);

bool dstar_is_end_frame(const uint8_t frame[DSTAR_FRAME_LEN]);

#ifdef __cplusplus
}
#endif
