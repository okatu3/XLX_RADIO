#pragma once
/* Transmit: analog microphone on an ADC1 pin -> 8 kHz -> AMBE encoder -> the link task sends it to the reflector
 * while the PTT pin is held at GND. Needs a callsign (NOCALL = receive only) and a linked reflector. */
#include <stdbool.h>
#include <stdint.h>

bool tx_start(void);
bool tx_available(void);             /* the firmware has a microphone and PTT pin */
bool tx_ptt_pressed(void);           /* PTT pin held at GND now */

/* Settings (NVS key "tx"). */
#define TX_MIC_DB_MIN -12
#define TX_MIC_DB_MAX 30
int tx_mic_db(void);
bool tx_set_mic_db(int db);
#define TX_GATE_DB_MIN -70
#define TX_GATE_DB_MAX -20
int tx_gate_db(void);                /* noise gate threshold in dBFS, 0 = off */
bool tx_set_gate_db(int db);
/* ADC oversampling 1, 2 or 4 (saved; used from the next start) */
int tx_mic_os(void);
bool tx_set_mic_os(int n);
/* AMBE encoder voicing bias 0..3 (0 = as mbelib-neo, default 2; saved, works at once) */
int tx_mic_voice(void);
bool tx_set_mic_voice(int n);
/* microphone processing: 1 = dstar_pc chain (noise reduction, EQ, AGC; default), 0 = plain high-pass + micgate */
int tx_mic_proc(void);
bool tx_set_mic_proc(int n);
void tx_get_message(char out[21]);   /* slow data message sent with our voice ("" = none) */
bool tx_set_message(const char *msg);

/* Link task side: what to send next. */
typedef enum { TXI_START, TXI_VOICE, TXI_END } tx_kind_t;
typedef struct {
    uint8_t kind;
    uint8_t ambe[9];
} tx_item_t;
bool tx_next(tx_item_t *it);         /* false = nothing waiting */

/* Local monitor (not saved; nothing is sent on the air): while PTT is held, hear the microphone in our own
 * speaker, either as the ADC reads it (raw) or through the AMBE encoder and decoder (codec). */
typedef enum { TX_MON_OFF, TX_MON_RAW, TX_MON_CODEC } tx_monitor_t;
void tx_set_monitor(tx_monitor_t m);
tx_monitor_t tx_monitor(void);

/* Record the next 1.2 s of microphone audio while PTT is held; print it (G.711 mu-law, base64). */
bool tx_rec_arm(void);
void tx_rec_dump(void (*out)(const char *line));

/* Called by the player task each 20 ms: runs the AMBE encoder there (it has the big stack). Returns true and
 * fills out[] when a monitor frame is to be played. */
bool tx_codec_poll(int16_t out[160]);
