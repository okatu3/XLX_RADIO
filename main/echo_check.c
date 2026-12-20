#include "echo_check.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "echo";

#define MAXF      300                         /* 6 s of each */
#define WINDOW_US (15 * 1000000LL)

static uint8_t (*s_tx)[9], (*s_rx)[9];
static uint8_t *s_rx_lost;                    /* 1 = this slot was missing in the stream */
static unsigned s_txn, s_rxn, s_lost;
static bool s_tx_on, s_rx_on;
static int64_t s_tx_end_us;
static volatile bool s_enabled;              /* "echodump on": 5.7 KB of RAM only while wanted */

static bool alloc(void)
{
    if (!s_tx) {
        s_tx = malloc(MAXF * 9);
        s_rx = malloc(MAXF * 9);
        s_rx_lost = malloc(MAXF);
        if (!s_tx || !s_rx || !s_rx_lost) {
            free(s_tx);
            free(s_rx);
            free(s_rx_lost);
            s_tx = s_rx = NULL;
            s_rx_lost = NULL;
            return false;
        }
    }
    return true;
}

static void release(void)
{
    free(s_tx);
    free(s_rx);
    free(s_rx_lost);
    s_tx = s_rx = NULL;
    s_rx_lost = NULL;
    s_txn = s_rxn = 0;
}

void echo_enable(bool on)
{
    s_enabled = on;
}

bool echo_enabled(void)
{
    return s_enabled;
}

void echo_tx_start(void)
{
    if (!s_enabled) {
        if (s_tx && !s_tx_on && !s_rx_on) {
            release();
        }
        s_tx_on = false;
        return;
    }
    s_tx_on = alloc();
    s_txn = 0;
    s_tx_end_us = 0;
}

void echo_tx_frame(const uint8_t ambe[9])
{
    if (s_tx_on && s_txn < MAXF) {
        memcpy(s_tx[s_txn++], ambe, 9);
    }
}

void echo_tx_end(void)
{
    if (s_tx_on) {
        s_tx_on = false;
        s_tx_end_us = esp_timer_get_time();
    }
}

void echo_rx_start(void)
{
    s_rx_on = s_tx && s_txn > 0 && s_tx_end_us && esp_timer_get_time() - s_tx_end_us < WINDOW_US;
    s_rxn = 0;
    s_lost = 0;
}

void echo_rx_lost(unsigned n)
{
    s_lost += n;
    while (s_rx_on && n-- && s_rxn < MAXF) {
        memset(s_rx[s_rxn], 0, 9);
        s_rx_lost[s_rxn++] = 1;
    }
}

void echo_rx_frame(const uint8_t ambe[9])
{
    if (s_rx_on && s_rxn < MAXF) {
        memcpy(s_rx[s_rxn], ambe, 9);
        s_rx_lost[s_rxn++] = 0;
    }
}

static int bitdiff(const uint8_t *a, const uint8_t *b)
{
    int n = 0;
    for (int i = 0; i < 9; ++i) {
        n += __builtin_popcount(a[i] ^ b[i]);
    }
    return n;
}

void echo_rx_end(void)
{
    if (!s_rx_on) {
        return;
    }
    s_rx_on = false;
    /* the echo may start a few frames late or early: try offsets and keep the one with most equal frames */
    int best = 0, best_same = -1;
    for (int off = -10; off <= 10; ++off) {
        int same = 0;
        for (unsigned i = 0; i < s_rxn; ++i) {
            int j = (int)i + off;
            if (j >= 0 && j < (int)s_txn && !s_rx_lost[i] && !memcmp(s_rx[i], s_tx[j], 9)) {
                same++;
            }
        }
        if (same > best_same) {
            best_same = same;
            best = off;
        }
    }
    unsigned diff = 0, bits = 0, extra = 0;
    for (unsigned i = 0; i < s_rxn; ++i) {
        int j = (int)i + best;
        if (s_rx_lost[i]) {
            continue;
        }
        if (j < 0 || j >= (int)s_txn) {
            extra++;
        } else if (memcmp(s_rx[i], s_tx[j], 9)) {
            diff++;
            bits += (unsigned)bitdiff(s_rx[i], s_tx[j]);
        }
    }
    ESP_LOGI(TAG, "echo check: sent %u frames, received %u (%u missing); %d identical, %u changed (%u bits), "
                  "%u extra; offset %d", s_txn, s_rxn, s_lost, best_same, diff, bits, extra, best);
}

void echo_dump(void (*out)(const char *line))
{
    char line[16 + 10 * 19];
    if (!s_tx || !s_txn) {
        out(s_enabled ? "no echo recorded yet: transmit, then let the echo play back\n"
                      : "echo recording is off: 'echodump on', transmit, let the echo play back, then 'echodump'\n");
        return;
    }
    for (int pass = 0; pass < 2; ++pass) {
        unsigned n = pass ? s_rxn : s_txn;
        uint8_t (*f)[9] = pass ? s_rx : s_tx;
        snprintf(line, sizeof(line), "%s %u\n", pass ? "RX" : "TX", n);
        out(line);
        for (unsigned i = 0; i < n; i += 10) {
            int p = 0;
            for (unsigned k = i; k < n && k < i + 10; ++k) {
                for (int b = 0; b < 9; ++b) {
                    p += snprintf(line + p, sizeof(line) - p, "%02x", f[k][b]);
                }
                line[p++] = k + 1 < i + 10 && k + 1 < n ? ' ' : '\n';
            }
            line[p] = 0;
            out(line);
        }
    }
    out("END\n");
}
