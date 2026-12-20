#include "link.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "dstar.h"
#include "echo_check.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "player.h"
#include "refl.h"
#include "status.h"
#include "tx.h"

static const char *TAG = "link";

/* Messages that would repeat every second while scanning go to debug level then. */
#define LOG_QUIET(quiet, ...) do { if (quiet) { ESP_LOGD(TAG, __VA_ARGS__); } else { ESP_LOGI(TAG, __VA_ARGS__); } } while (0)

/* Same timing as dstar_pc/engine.c */
#define CONNECT_RETRY_MS  5000
#define KEEPALIVE_MS      3000
#define LINK_TIMEOUT_MS   30000
#define STREAM_TIMEOUT_MS 1000
#define REFUSED_RETRY_MS  60000
#define RESOLVE_AGAIN_MS  30000    /* no ACK for this long: look the host name up again (dynamic DNS) */
#define SCAN_NO_ACK_MS    2000       /* scanning: give up on a channel that does not answer within this */
#define MAX_GAP_FILL      10        /* missing frames we fill with silence; a bigger jump is treated as a resync */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static bool have_ip(void)
{
    esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip;
    return n && esp_netif_get_ip_info(n, &ip) == ESP_OK && ip.ip.addr != 0;
}

static bool resolve(const char *host, uint16_t port, struct sockaddr_in *out)
{
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM };
    struct addrinfo *res = NULL;
    char ps[8];
    snprintf(ps, sizeof(ps), "%u", (unsigned)port);
    if (getaddrinfo(host, ps, &hints, &res) != 0 || !res) {
        return false;
    }
    memcpy(out, res->ai_addr, sizeof(*out));
    freeaddrinfo(res);
    return true;
}

/* ---------------------------------------------------------------- the call being received */
static struct {
    bool active;
    uint16_t sid;
    int64_t last;               /* ms of the last frame */
    int next_seq;               /* expected next position 0..20, -1 = unknown */
    dstar_rx_t sd;
    uint16_t ended_sid;         /* stream that just ended: ignore its late packets */
    int64_t ended_at;
} R;

static void rx_start(const uint8_t *header, uint16_t sid, int64_t t)
{
    char my[9] = "?", sfx[5] = "", ur[9] = "", rpt1[9] = "";
    if (header) {
        dstar_header_t h;
        dstar_header_unpack(header, &h);
        dstar_get_field(my, h.my, DSTAR_CALL_LEN);
        dstar_get_field(sfx, h.suffix, DSTAR_SUFFIX_LEN);
        dstar_get_field(ur, h.ur, DSTAR_CALL_LEN);
        dstar_get_field(rpt1, h.rpt1, DSTAR_CALL_LEN);
    }
    if (R.active) {
        player_push_end();                    /* a new stream replaced the old one without an end frame */
    }
    R.active = true;
    R.sid = sid;
    R.last = t;
    R.next_seq = -1;
    dstar_rx_init(&R.sd);
    status_rx_start(my, sfx, ur, rpt1);
    player_push_start();
    echo_rx_start();
    ESP_LOGI(TAG, "RX start  MY %s/%s  UR %s  RPT1 %s", my, sfx, ur, rpt1);
}

static void rx_finish(const char *why)
{
    if (!R.active) {
        return;
    }
    R.active = false;
    R.ended_sid = R.sid;
    R.ended_at = now_ms();
    player_push_end();
    ESP_LOGI(TAG, "RX end%s", why);
    echo_rx_end();
}

static void rx_voice(unsigned seq, const uint8_t frame[DSTAR_FRAME_LEN], int64_t t)
{
    R.last = t;
    if (R.next_seq >= 0 && (int)seq != R.next_seq) {
        unsigned gap = (seq + DSTAR_SUPERFRAME - (unsigned)R.next_seq) % DSTAR_SUPERFRAME;
        if (gap > (unsigned)(DSTAR_SUPERFRAME - 3)) {
            return;                           /* a duplicate or a late packet: already played past it */
        }
        if (gap <= MAX_GAP_FILL) {
            player_push_lost(gap);
            status_add_lost(gap);
            echo_rx_lost(gap);
        }
    }
    R.next_seq = (int)((seq + 1) % DSTAR_SUPERFRAME);
    player_push_voice(frame);                 /* the first 9 bytes are the AMBE */
    echo_rx_frame(frame);
    if (dstar_rx_frame(&R.sd, frame)) {
        char msg[21];
        dstar_rx_message(&R.sd, msg);
        status_rx_message(msg);
    }
}

/* ---------------------------------------------------------------- our transmission (tx.c encodes, we send) */
/* The encoder hands frames over in bursts (a frame sometimes takes 50 ms to encode, then the next ones come at
 * once), and a reflector or echo node plays them as they arrive. So they wait here in a small buffer and go
 * out one every 20 ms, starting PACE_PREFILL frames after the first one. */
#define PACE_RING     32
#define PACE_PREFILL  3
#define FRAME_US      20000

static struct {
    bool active;
    bool ending;                /* TXI_END came: send what is buffered, then the end packet */
    uint16_t sid;
    dstar_header_t h;
    dstar_tx_t sd;
    uint32_t counter;           /* DCS packet counter */
    uint8_t ring[PACE_RING][DSTAR_AMBE_LEN];
    unsigned head, count;
    bool started;               /* the prefill is done, frames are going out */
    int64_t next_us;            /* when the next frame is due */
    uint32_t sent, errors, skipped;
    int64_t t0;
} T;

static void tx_send(int sock, const struct sockaddr_in *to, const uint8_t *p, size_t n)
{
    if (n && sendto(sock, p, n, 0, (const struct sockaddr *)to, sizeof(*to)) != (int)n) {
        T.errors++;
    }
}

static void tx_end_stream(int sock, const struct sockaddr_in *to, const refl_cfg_t *rc)
{
    static uint8_t pkt[REFL_MAX_PKT];
    static const uint8_t none[DSTAR_FRAME_LEN];
    if (!T.active) {
        return;
    }
    echo_tx_end();
    T.active = false;
    tx_send(sock, to, pkt, refl_tx_voice(rc, T.sid, &T.h, T.sd.seq, true, none, T.counter++,
                                         T.sd.has_msg ? T.sd.msg : NULL, pkt));
    ESP_LOGI(TAG, "TX end sent: %u frames in %d ms, %u send errors, %u late frames skipped", (unsigned)T.sent,
             (int)((esp_timer_get_time() - T.t0) / 1000), (unsigned)T.errors, (unsigned)T.skipped);
}

/* Takes what the transmit task has encoded and sends voice frames on a steady 20 ms clock.
 * `up`: linked (otherwise everything is dropped). */
static void tx_pump(int sock, const struct sockaddr_in *to, const refl_cfg_t *rc, bool up)
{
    static uint8_t pkt[REFL_MAX_PKT];
    tx_item_t it;
    while (tx_next(&it)) {
        if (it.kind == TXI_START) {
            if (!up) {
                continue;
            }
            memset(&T, 0, sizeof(T));
            T.active = true;
            T.t0 = esp_timer_get_time();
            do {
                T.sid = (uint16_t)esp_random();
            } while (T.sid == 0);
            refl_make_header(rc, "CQCQCQ", "", &T.h);
            char msg[21];
            tx_get_message(msg);
            dstar_tx_init(&T.sd, msg);
            /* DExtra: the header opens the stream on the reflector; send it more than once against UDP loss */
            size_t n = refl_tx_header(rc, T.sid, &T.h, pkt);
            for (int i = 0; i < 3; ++i) {
                tx_send(sock, to, pkt, n);
            }
            echo_tx_start();
            ESP_LOGI(TAG, "TX start  MY %s  RPT1 %.8s  RPT2 %.8s", rc->mycall, T.h.rpt1, T.h.rpt2);
        } else if (it.kind == TXI_VOICE && T.active && !T.ending) {
            if (T.count == PACE_RING) {                 /* far behind: drop the oldest */
                T.head = (T.head + 1) % PACE_RING;
                T.count--;
                T.skipped++;
            }
            memcpy(T.ring[(T.head + T.count) % PACE_RING], it.ambe, DSTAR_AMBE_LEN);
            T.count++;
        } else if (it.kind == TXI_END && T.active) {
            T.ending = true;
        }
    }
    if (!T.active) {
        return;
    }
    if (!up) {
        T.active = false;
        return;
    }
    int64_t now = esp_timer_get_time();
    if (!T.started) {
        if (T.count < PACE_PREFILL && !T.ending) {
            return;
        }
        T.started = true;
        T.next_us = now;
    }
    while (T.count > 0 && now >= T.next_us) {
        uint8_t fr[DSTAR_FRAME_LEN];
        unsigned seq = dstar_tx_frame(&T.sd, T.ring[T.head], fr);
        echo_tx_frame(T.ring[T.head]);
        T.head = (T.head + 1) % PACE_RING;
        T.count--;
        tx_send(sock, to, pkt, refl_tx_voice(rc, T.sid, &T.h, seq, false, fr, T.counter++,
                                             T.sd.has_msg ? T.sd.msg : NULL, pkt));
        T.sent++;
        T.next_us += FRAME_US;
        if (now - T.next_us > 4 * FRAME_US) {
            T.next_us = now;                            /* we were held up: do not send a burst to catch up */
        }
    }
    if (T.count == 0 && T.started && now >= T.next_us && !T.ending) {
        T.next_us = now;                                /* ran dry: the next frame goes out when it comes */
    }
    if (T.ending && T.count == 0) {
        tx_end_stream(sock, to, rc);
    }
}

/* ---------------------------------------------------------------- task */
static void link_task(void *arg)
{
    (void)arg;
    static uint8_t pkt[REFL_MAX_PKT];
    int scan_idx = 0;
    uint32_t last_gen = 0;

    for (;;) {
        /* ---- wait for the network and a callsign */
        while (!have_ip()) {
            status_set_link(LINK_NO_WIFI);
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        uint32_t gen = cfg_generation();
        radio_cfg_t cfg;
        cfg_get(&cfg);
        if (!cfg.callsign[0]) {
            status_set_link(LINK_NO_CALL);
            ESP_LOGW(TAG, "no callsign set: type  call <your callsign>  on the console");
            while (cfg_generation() == gen) {
                vTaskDelay(pdMS_TO_TICKS(500));
            }
            continue;
        }
        static scan_cfg_t sc;
        scan_get(&sc);
        bool scanning = XR_HAVE_SCAN && sc.on && sc.n > 0;
        if (gen != last_gen) {
            scan_idx = 0;                     /* settings changed: scan from the first channel */
            last_gen = gen;
        }
        refl_cfg_t rc;
        radio_cfg_to_refl(&cfg, &rc);
        const char *host = cfg.host;
        uint16_t port = radio_cfg_port(&cfg);
        if (scanning) {
            scan_idx %= sc.n;
            const scan_chan_t *ch = &sc.ch[scan_idx];
            rc.proto = (refl_proto_t)ch->proto;
            snprintf(rc.reflector, sizeof(rc.reflector), "%s", ch->reflector);
            rc.module = ch->module;
            host = ch->host;
            port = ch->port ? ch->port : refl_default_port(rc.proto);
        }
        status_set_target(rc.reflector, rc.module, (uint8_t)rc.proto, scanning, scan_idx);
        status_set_scan_hold(false);

        status_set_link(LINK_RESOLVING);
        struct sockaddr_in to;
        status_set_addr("", 0);
        if (!resolve(host, port, &to)) {
            if (scanning) {
                ESP_LOGW(TAG, "scan: cannot resolve %s, next channel", host);
                scan_idx++;
                vTaskDelay(pdMS_TO_TICKS(200));
            } else {
                ESP_LOGW(TAG, "cannot resolve %s (DNS), retrying in 5 s", host);
                vTaskDelay(pdMS_TO_TICKS(5000));
            }
            continue;
        }
        int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock < 0) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        struct timeval tv = { .tv_sec = 0, .tv_usec = 2000 };   /* short: our voice frames are sent from this loop */
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        /* Bind to the protocol port when it is free: some reflectors answer only to the standard source port. */
        struct sockaddr_in me = { .sin_family = AF_INET, .sin_port = htons(port),
                                  .sin_addr.s_addr = htonl(INADDR_ANY) };
        if (bind(sock, (struct sockaddr *)&me, sizeof(me)) != 0) {
            ESP_LOGW(TAG, "local port %u busy, using any port", (unsigned)port);
        }
        char ipstr[16];
        inet_ntoa_r(to.sin_addr, ipstr, sizeof(ipstr));
        LOG_QUIET(scanning, "%s %s %c at %s:%u as %s %c", rc.proto == REFL_DCS ? "DCS" : "DExtra", rc.reflector, rc.module,
                 ipstr, (unsigned)ntohs(to.sin_port), rc.mycall, rc.mymod);

        status_set_addr(ipstr, ntohs(to.sin_port));
        link_state_t link = LINK_CONNECTING;
        status_set_link(link);
        int64_t t_try = -1000000, t_ka = 0, t_rx = now_ms(), t_conn = now_ms(), t_up = 0;
        memset(&R, 0, sizeof(R));
        memset(&T, 0, sizeof(T));
        bool again = false;          /* leave the loop and resolve the host name again */
        bool sent_connect = false;
        bool heard = false;          /* scanning: something was heard on this channel */

        while (cfg_generation() == gen && have_ip() && !again) {
            int64_t t = now_ms();
            if (scanning) {
                /* Stay while a call is heard and for hang_s after it; otherwise move on after dwell_ms (or
                 * after SCAN_NO_ACK_MS when the channel does not answer). */
                bool hold = R.active || T.active || (heard && t - R.ended_at < (int64_t)sc.hang_s * 1000);
                status_set_scan_hold(hold);
                bool done = link == LINK_UP ? t - t_up > sc.dwell_ms
                                            : t - t_conn > (sc.dwell_ms > SCAN_NO_ACK_MS ? sc.dwell_ms : SCAN_NO_ACK_MS);
                if (!hold && done) {
                    scan_idx++;
                    break;
                }
            } else if (link == LINK_CONNECTING && t - t_conn > RESOLVE_AGAIN_MS) {
                again = true;        /* the reflector may have moved to another address */
                break;
            }
            if ((link == LINK_CONNECTING && t - t_try > CONNECT_RETRY_MS) ||
                (link == LINK_REFUSED && t - t_try > REFUSED_RETRY_MS)) {
                size_t n = refl_connect(&rc, pkt);
                sendto(sock, pkt, n, 0, (struct sockaddr *)&to, sizeof(to));
                t_try = t;
                sent_connect = true;
                if (link == LINK_REFUSED) {
                    link = LINK_CONNECTING;
                    status_set_link(link);
                }
                LOG_QUIET(scanning, "connecting ...");
            }
            if (link == LINK_UP && t - t_ka > KEEPALIVE_MS) {
                size_t n = refl_keepalive(&rc, pkt);
                sendto(sock, pkt, n, 0, (struct sockaddr *)&to, sizeof(to));
                t_ka = t;
            }
            if (link == LINK_UP && t - t_rx > LINK_TIMEOUT_MS) {
                ESP_LOGW(TAG, "nothing from the reflector for 30 s: looking up the host and linking again");
                rx_finish(" (link lost)");
                link = LINK_CONNECTING;
                status_set_link(link);
                again = true;
            }

            tx_pump(sock, &to, &rc, link == LINK_UP);

            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            int n = recvfrom(sock, pkt, sizeof(pkt), 0, (struct sockaddr *)&from, &fl);
            t = now_ms();
            if (n > 0 && from.sin_addr.s_addr == to.sin_addr.s_addr) {
                t_rx = t;
                refl_pkt_t r = refl_parse(&rc, pkt, (size_t)n);
                if (r.kind == RP_ACK && link != LINK_UP) {
                    link = LINK_UP;
                    status_set_link(link);
                    t_ka = 0;
                    t_up = t;
                    LOG_QUIET(scanning, "linked to %s %c", rc.reflector,
                                  rc.module);
                } else if (r.kind == RP_NAK && rc.proto == REFL_DCS && toupper(pkt[8]) != toupper((unsigned char)rc.module)) {
                    /* xlxd answers a DCS unlink with a NAK for module ' ': the reply to the unlink of the
                     * channel we just left (same local port), not a refusal of this link */
                    ESP_LOGD(TAG, "NAK for module '%c' ignored (unlink reply)", pkt[8]);
                } else if (r.kind == RP_NAK) {
                    ESP_LOGE(TAG, "the reflector refused the link (NAK): callsign not allowed or wrong module");
                    rx_finish("");
                    link = LINK_REFUSED;
                    status_set_link(link);
                    t_try = t;
                } else if (link == LINK_UP && !T.active && (r.kind == RP_HEADER || r.kind == RP_VOICE)) {
                    bool late = !R.active && r.sid == R.ended_sid && t - R.ended_at < 2000;
                    if (!late && (!R.active || r.sid != R.sid)) {
                        /* DExtra sends the header first; if we joined in the middle of a call (or the header
                         * was lost) start anyway with an unknown caller. DCS carries it in every packet. */
                        rx_start(r.has_header ? r.header : NULL, r.sid, t);
                        if (scanning && !heard) {
                            ESP_LOGI(TAG, "scan: stopped on %s %c", rc.reflector, rc.module);
                        }
                        heard = true;
                    }
                    if (r.kind == RP_VOICE && R.active && r.sid == R.sid) {
                        if (r.end) {
                            rx_finish("");
                        } else {
                            rx_voice(r.seq, r.frame, t);
                        }
                    }
                }
            }
            if (R.active && t - R.last > STREAM_TIMEOUT_MS) {
                rx_finish(" (no end frame)");
            }
        }

        /* settings changed, Wi-Fi lost or the next scan channel. Unlink even when no ACK came yet: a late
         * ACK would leave the reflector sending us this module while we listen to the next one. */
        rx_finish("");
        if (link == LINK_UP) {
            tx_end_stream(sock, &to, &rc);
        }
        T.active = false;
        if (sent_connect) {
            size_t n = refl_disconnect(&rc, pkt);
            sendto(sock, pkt, n, 0, (struct sockaddr *)&to, sizeof(to));
            LOG_QUIET(scanning, "unlinked");
        }
        close(sock);
    }
}

bool link_start(void)
{
    return xTaskCreatePinnedToCore(link_task, "link", 8192, NULL, 8, NULL, 0) == pdPASS;
}
