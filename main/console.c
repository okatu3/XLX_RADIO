#include "console.h"
#include "crashinfo.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg_parse.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "player.h"
#include "sdkconfig.h"
#include "status.h"
#include "echo_check.h"
#include "tx.h"
#include "driver/gpio.h"
#include "i2c_bus.h"
#if CONFIG_XR_ES8388
#include "es8388.h"
#endif
#include "wifi_net.h"

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#else
#include "driver/uart.h"
#define CON_UART ((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM)
#endif

/* ---------------------------------------------------------------- port */
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
static void io_raw(const char *s, size_t n)
{
    usb_serial_jtag_write_bytes(s, n, pdMS_TO_TICKS(50));
}

static bool io_getc(uint8_t *ch)
{
    return usb_serial_jtag_read_bytes(ch, 1, portMAX_DELAY) == 1;
}

static bool io_init(void)
{
    usb_serial_jtag_driver_config_t c = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    c.rx_buffer_size = 512;
    c.tx_buffer_size = 1024;
    return usb_serial_jtag_driver_install(&c) == ESP_OK;
}
#else
static void io_raw(const char *s, size_t n)
{
    uart_write_bytes(CON_UART, s, n);
}

static bool io_getc(uint8_t *ch)
{
    return uart_read_bytes(CON_UART, ch, 1, portMAX_DELAY) == 1;
}

static bool io_init(void)
{
    return uart_driver_install(CON_UART, 512, 1024, 0, NULL, 0) == ESP_OK;
}
#endif

static void out(const char *s)
{
    char tmp[128];
    size_t k = 0;
    for (; *s; ++s) {
        if (k > sizeof(tmp) - 3) {
            io_raw(tmp, k);
            k = 0;
        }
        if (*s == '\n') {
            tmp[k++] = '\r';
        }
        tmp[k++] = *s;
    }
    if (k) {
        io_raw(tmp, k);
    }
}

static void outf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void outf(const char *fmt, ...)
{
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    out(b);
}

static int readline(const char *prompt, char *buf, size_t n)
{
    size_t len = 0;
    int esc = 0;
    bool last_cr = false;
    out(prompt);
    for (;;) {
        uint8_t ch;
        if (!io_getc(&ch)) {
            continue;
        }
        if (esc == 1) {
            esc = (ch == '[' || ch == 'O') ? 2 : 0;
            continue;
        }
        if (esc == 2) {
            if (ch >= 0x40 && ch <= 0x7E) {
                esc = 0;
            }
            continue;
        }
        if (ch == 0x1B) {
            esc = 1;
            continue;
        }
        if (ch == '\n' && last_cr) {
            last_cr = false;
            continue;
        }
        last_cr = (ch == '\r');
        if (ch == '\r' || ch == '\n') {
            out("\n");
            buf[len] = '\0';
            return (int)len;
        }
        if (ch == 0x03) {
            out("^C\n");
            buf[0] = '\0';
            return 0;
        }
        if (ch == 0x08 || ch == 0x7F) {
            if (len) {
                len--;
                io_raw("\b \b", 3);
            }
            continue;
        }
        if (ch >= 0x20 && ch < 0x7F && len < n - 1) {
            buf[len++] = (char)ch;
            io_raw((const char *)&ch, 1);
        }
    }
}

/* ---------------------------------------------------------------- commands */
static void upcase(char *s)
{
    for (; *s; ++s) {
        *s = (char)toupper((unsigned char)*s);
    }
}

static void show(void)
{
    radio_cfg_t c;
    cfg_get(&c);
    char ip[16], mask[16], gw[16], dns[16];
    outf("Edition   : %s\n", XR_EDITION);
    outf("Wi-Fi     : SSID \"%s\"  password %s\n", c.net.ssid, c.net.pass[0] ? "(set)" : "(none)");
    wifi2_cfg_t w2;
    if (wifi2_load(&w2) && w2.ssid[0]) {
        outf("Wi-Fi 2   : SSID \"%s\"  password %s  (backup, DHCP)\n", w2.ssid, w2.pass[0] ? "(set)" : "(none)");
    } else {
        out("Wi-Fi 2   : (none:  wifi2 <SSID> <password>)\n");
    }
    if (c.net.dhcp) {
        out("IP        : DHCP\n");
    } else {
        cfg_ipv4_str(c.net.ip, ip);
        cfg_ipv4_str(c.net.mask, mask);
        cfg_ipv4_str(c.net.gw, gw);
        cfg_ipv4_str(c.net.dns, dns);
        outf("IP        : static %s  mask %s  gw %s  dns %s\n", ip, mask, gw, dns);
    }
    if (radio_cfg_is_nocall(c.callsign)) {
        outf("Callsign  : %s  (no callsign, receive only; links as \"%s %c\")\n", NOCALL, NOCALL, NOCALL_MODULE);
    } else {
        outf("Callsign  : %s  (our module %c)\n", c.callsign[0] ? c.callsign : "(not set: call <CALLSIGN>)", c.mymod);
    }
    outf("Reflector : %s %c  host %s  %s port %u\n", c.reflector, c.module, c.host,
         c.proto == REFL_DCS ? "DCS" : "DExtra", (unsigned)radio_cfg_port(&c));
    outf("Volume    : %d / %d%s\n", c.volume, VOLUME_MAX, status_muted() ? "  (muted)" : "");
    if (tx_available()) {
        char msg[21];
        tx_get_message(msg);
        outf("Transmit  : mic GPIO %d, PTT GPIO %d to GND; mic gain %+d dB; noise gate %d dBFS (0 = off); "
             "message \"%s\"%s\n", CONFIG_XR_MIC_ADC, CONFIG_XR_PTT, tx_mic_db(), tx_gate_db(), msg,
             radio_cfg_is_nocall(c.callsign) ? "  (off: NOCALL)" : "");
    } else {
        out("Transmit  : not in this build (no microphone / PTT pin)\n");
    }
}

static void mic_test(void)
{
    out("microphone level for 10 s (speak normally; aim for about -20 dBFS, peaks below -6):\n");
    for (int i = 0; i < 20; ++i) {
        vTaskDelay(pdMS_TO_TICKS(500));
        radio_status_t st;
        status_get(&st);
        float db = st.mic_dbfs < -60.0f ? -60.0f : st.mic_dbfs;
        char bar[41];
        int n = (int)((db + 60.0f) * 40.0f / 60.0f);
        for (int k = 0; k < 40; ++k) {
            bar[k] = k < n ? '#' : '.';
        }
        bar[40] = '\0';
        outf("%6.1f dBFS |%s|\n", (double)st.mic_dbfs, bar);
    }
}

static void status(void)
{
    radio_status_t st;
    status_get(&st);
    wifi_net_print_status(out);
    radio_cfg_t c;
    cfg_get(&c);
    if (st.addr[0]) {
        outf("Link      : %s  %s %c  -> %s:%u\n", link_state_name(st.link), st.cur_reflector, st.cur_module, st.addr,
             (unsigned)st.port);
    } else {
        outf("Link      : %s  %s %c  (address not resolved yet)\n", link_state_name(st.link), st.cur_reflector,
             st.cur_module);
    }
    outf("Callsign  : %s\n", c.callsign[0] ? c.callsign : "(not set)");
    if (st.scanning) {
        outf("Scan      : ON, channel %d%s\n", st.scan_idx + 1, st.scan_hold ? "  (holding: call heard)" : "");
    } else {
        outf("Host      : %s\n", c.host);
    }
    if (st.rx_active) {
        outf("Receiving : %s/%s  UR %s  RPT1 %s  \"%s\"\n", st.rx_my, st.rx_suffix, st.rx_ur, st.rx_rpt1, st.rx_msg);
    }
    if (st.last_my[0]) {
        outf("Last heard: %s\n", st.last_my);
    }
    if (tx_available()) {
        outf("PTT       : %s   mic level %.1f dBFS\n", tx_ptt_pressed() ? "PRESSED (GPIO to GND)" : "released",
             (double)st.mic_dbfs);
    }
    if (st.tx_active) {
        outf("TRANSMITTING %d s\n", (int)((esp_timer_get_time() - st.tx_start_us) / 1000000));
    } else if (st.tx_note[0]) {
        outf("Last PTT  : could not transmit (%s)\n", st.tx_note);
    }
    outf("Edition   : %s\n", XR_EDITION);
    outf("Calls %u   lost frames %u   buffer underruns %u   free heap %u (lowest %u)\n", (unsigned)st.calls,
         (unsigned)st.lost_frames, (unsigned)st.underruns, (unsigned)esp_get_free_heap_size(),
         (unsigned)esp_get_minimum_free_heap_size());
}

static void help(void)
{
    out("Commands (settings are saved at once):\n"
        "  show                          settings\n"
        "  status                        Wi-Fi, link, what is being received\n"
        "  wifi <SSID> [password]        Wi-Fi network (use \"quotes\" for spaces); reboot to apply\n"
        "  wifi2 <SSID> [password]       backup network (DHCP), used when the first cannot be reached\n"
        "  wifi2 -                       no backup network; reboot to apply\n"
        "  ip dhcp                       get the address by DHCP (default); reboot to apply\n"
        "  ip <addr> <mask> <gw> [dns]   static address; reboot to apply\n"
        "  wifiscan                      list Wi-Fi networks\n"
        "  call <CALLSIGN> [A..Z]        your callsign for the link, and our module letter (default D)\n"
        "  call NOCALL                   no callsign: listen only (default; PTT does nothing)\n"
        "  refl <NAME> <MODULE> [HOST] [dextra|dcs] [port]\n"
        "                                reflector; HOST = IP address or DNS name, e.g.\n"
        "                                  refl XRF076 B xrf076.xreflector-jp.org\n"
        "                                  refl XLX123 C xlx123.example.org dcs\n"
        "                                (HOST may be left out only when NAME stays the same)\n"
        "  host <HOST>                   change only the address (IP or DNS name)\n"
        "  module <A..Z>                 change only the module\n"
        "  proto <dextra|dcs>            link protocol (DExtra UDP 30001, DCS UDP 30051)\n"
        "  relink                        unlink and link again\n"
#if XR_HAVE_SCAN
        "  scan                          scan list and state\n"
        "  scan add <NAME> <MODULES> [HOST] [dextra|dcs]\n"
        "                                add channels, e.g.  scan add XRF076 ABCDE\n"
        "                                (HOST may be left out for a reflector already set or listed)\n"
        "  scan del <n> | scan clear     remove channel n / all\n"
        "  scan on | scan off            start / stop scanning (off = back to the 'refl' channel)\n"
        "  scan dwell <ms>               time on each quiet channel (300..10000, default 1000)\n"
        "  scan hang <s>                 stay after a call ended (0..600, default 5)\n"
#endif
        "  mic                           microphone gain and a 10 s level meter\n"
        "  mic <-12..30>                 microphone gain in dB (0 = as the ADC reads it)\n"
        "  micproc 1 | 0                 1 = dstar_pc processing (noise reduction, EQ, AGC; default), 0 = plain gate\n"
        "  micvoice <0..3>               encoder voicing: higher = smoother vowels, less rasp (0 = original, default 2)\n"
        "  micos 1 | 2 | 4               ADC oversampling (default 4: less ADC noise; takes effect after reboot)\n"
        "  micgate <-70..-20> | off      noise gate: quieter than this (dBFS) is sent as silence (default -45)\n"
        "  mictest raw | codec | off     hold PTT to hear the microphone in the speaker (nothing is sent):\n"
        "                                raw = as the ADC reads it, codec = through the AMBE codec\n"
        "  micrec | micdump              record 1.2 s of the microphone at the next PTT / print it (base64)\n"
        "  echodump [on|off]             record our transmission and its echo (off by default) / print them in hex\n"
        "  txmsg <text> | txmsg -        20-character message sent with our voice / none\n"
        "  i2cscan                       list the I2C devices that answer (OLED, ES8388, ...)\n"
#if CONFIG_XR_ES8388
        "  esmic jack | headset          ES8388 microphone: MIC/LINE jack or the headset (TRRS) mic (not saved)\n"
        "  esinit                        set up the ES8388 again (after fixing the wiring)\n"
        "  esgain <0..8>                 ES8388 microphone preamp, 3 dB steps (8 = +24 dB, the default; not saved)\n"
#endif
        "  vol <0..20>                   volume (14 = 0 dB)\n"
        "  mute | unmute\n"
        "  beep                          1 kHz test tone for 1 s (check the speaker wiring)\n"
        "  crash | crash clear           what made the radio restart last time / forget it\n"
        "  reboot\n"
        "  factory                       erase all settings and reboot\n");
}

#if XR_HAVE_SCAN
static bool valid_host(const char *h)
{
    if (!h[0] || strlen(h) > RCFG_HOST_MAX) {
        return false;
    }
    for (; *h; ++h) {
        if (!isalnum((unsigned char)*h) && *h != '.' && *h != '-') {
            return false;
        }
    }
    return true;
}

static void scan_list(void)
{
    scan_cfg_t sc;
    radio_status_t st;
    scan_get(&sc);
    status_get(&st);
    outf("Scan %s, %u channel(s), dwell %u ms, hang %u s\n", sc.on ? "ON" : "off", (unsigned)sc.n,
         (unsigned)sc.dwell_ms, (unsigned)sc.hang_s);
    for (int i = 0; i < sc.n; ++i) {
        const scan_chan_t *c = &sc.ch[i];
        bool here = st.scanning && st.scan_idx == i;
        outf(" %c%2d  %-8s %c  %-6s %s%s\n", here ? '>' : ' ', i + 1, c->reflector, c->module,
             c->proto == REFL_DCS ? "DCS" : "DExtra", c->host, here && st.scan_hold ? "  (holding: call heard)" : "");
    }
}

static void scan_cmd(int argc, char **argv, const radio_cfg_t *rc)
{
    static scan_cfg_t sc;
    scan_get(&sc);
    const char *sub = argc >= 2 ? argv[1] : "";

    if (argc == 1 || !strcasecmp(sub, "list")) {
        scan_list();
        return;
    }
    if (!strcasecmp(sub, "on") || !strcasecmp(sub, "off")) {
        sc.on = !strcasecmp(sub, "on");
        if (sc.on && sc.n == 0) {
            out("ERR: the scan list is empty:  scan add XRF076 ABCDE\n");
            return;
        }
        scan_set(&sc, true) ? outf("scan %s\n", sc.on ? "ON" : "off") : out("ERR: save failed\n");
        return;
    }
    if (!strcasecmp(sub, "clear")) {
        sc.n = 0;
        sc.on = false;
        scan_set(&sc, true);
        out("scan list cleared\n");
        return;
    }
    if (!strcasecmp(sub, "del") && argc == 3) {
        int i = atoi(argv[2]);
        if (i < 1 || i > sc.n) {
            out("ERR: no such channel (see 'scan')\n");
            return;
        }
        memmove(&sc.ch[i - 1], &sc.ch[i], (size_t)(sc.n - i) * sizeof(sc.ch[0]));
        sc.n--;
        if (sc.n == 0) {
            sc.on = false;
        }
        scan_set(&sc, true);
        scan_list();
        return;
    }
    if (!strcasecmp(sub, "dwell") && argc == 3) {
        int v = atoi(argv[2]);
        if (v < 300 || v > 10000) {
            out("ERR: dwell 300..10000 ms\n");
            return;
        }
        sc.dwell_ms = (uint16_t)v;
        scan_set(&sc, true);
        outf("dwell %d ms\n", v);
        return;
    }
    if (!strcasecmp(sub, "hang") && argc == 3) {
        int v = atoi(argv[2]);
        if (v < 0 || v > 600) {
            out("ERR: hang 0..600 s\n");
            return;
        }
        sc.hang_s = (uint16_t)v;
        scan_set(&sc, true);
        outf("hang %d s\n", v);
        return;
    }
    if (!strcasecmp(sub, "add") && argc >= 4 && argc <= 6) {
        char *name = argv[2], *mods = argv[3];
        upcase(name);
        upcase(mods);
        if (!radio_cfg_valid_reflector(name) || !mods[0]) {
            out("ERR: e.g.  scan add XRF076 ABCDE  or  scan add XLX123 C xlx123.example.org dcs\n");
            return;
        }
        for (const char *m = mods; *m; ++m) {
            if (!isalpha((unsigned char)*m)) {
                out("ERR: modules are letters A..Z, e.g. ABCD\n");
                return;
            }
        }
        /* address and protocol: given, or taken from the reflector already set or already in the list */
        const char *host = NULL;
        uint8_t proto = REFL_DEXTRA;
        uint16_t port = 0;
        if (!strcmp(name, rc->reflector)) {
            host = rc->host;
            proto = rc->proto;
            port = rc->port;
        }
        for (int i = 0; i < sc.n && !host; ++i) {
            if (!strcmp(sc.ch[i].reflector, name)) {
                host = sc.ch[i].host;
                proto = sc.ch[i].proto;
                port = sc.ch[i].port;
            }
        }
        if (argc >= 5) {
            if (!valid_host(argv[4])) {
                out("ERR: host is an IPv4 address or a DNS name\n");
                return;
            }
            host = argv[4];
            port = 0;
        }
        if (argc == 6) {
            if (!strcasecmp(argv[5], "dcs")) {
                proto = REFL_DCS;
            } else if (!strcasecmp(argv[5], "dextra")) {
                proto = REFL_DEXTRA;
            } else {
                out("ERR: protocol is dextra or dcs\n");
                return;
            }
            port = 0;
        }
        if (!host) {
            outf("ERR: give the address of %s (IP or DNS name):  scan add %s %s <HOST>\n", name, name, mods);
            return;
        }
        int added = 0;
        for (const char *m = mods; *m; ++m) {
            if (sc.n >= SCAN_MAX) {
                outf("ERR: the list holds %d channels\n", SCAN_MAX);
                break;
            }
            bool dup = false;
            for (int i = 0; i < sc.n; ++i) {
                dup |= !strcmp(sc.ch[i].reflector, name) && sc.ch[i].module == *m;
            }
            if (dup) {
                continue;
            }
            scan_chan_t *c = &sc.ch[sc.n++];
            memset(c, 0, sizeof(*c));
            snprintf(c->reflector, sizeof(c->reflector), "%s", name);
            c->module = *m;
            c->proto = proto;
            c->port = port;
            snprintf(c->host, sizeof(c->host), "%s", host);
            added++;
        }
        scan_set(&sc, true);
        outf("%d channel(s) added%s\n", added, sc.on ? "" : "  (start with 'scan on')");
        scan_list();
        return;
    }
    out("ERR: see 'help' for the scan commands\n");
}
#endif

static void execute(char *line)
{
    char *argv[8];
    int argc = cfg_tokenize(line, argv, 8);
    if (argc <= 0) {
        if (argc < 0) {
            out("ERR: bad quotes or too many words\n");
        }
        return;
    }
    char *cmd = argv[0];
    for (char *p = cmd; *p; ++p) {
        *p = (char)tolower((unsigned char)*p);
    }
    radio_cfg_t c;
    cfg_get(&c);

    if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) {
        help();
    } else if (!strcmp(cmd, "show")) {
        show();
    } else if (!strcmp(cmd, "status")) {
        status();
    } else if (!strcmp(cmd, "wifiscan")) {
        wifi_net_scan_print(out);
    } else if (!strcmp(cmd, "scan")) {
#if XR_HAVE_SCAN
        scan_cmd(argc, argv, &c);
#else
        out("scan is not in the SIMPLE edition (Wi-Fi networks: wifiscan)\n");
#endif
    } else if (!strcmp(cmd, "wifi") && (argc == 2 || argc == 3)) {
        const char *pass = argc == 3 ? argv[2] : "";
        if (!cfg_valid_ssid(argv[1]) || !cfg_valid_pass(pass)) {
            out("ERR: SSID 1..32 bytes, password empty (open network) or 8..64 characters\n");
            return;
        }
        snprintf(c.net.ssid, sizeof(c.net.ssid), "%s", argv[1]);
        snprintf(c.net.pass, sizeof(c.net.pass), "%s", pass);
        cfg_set(&c, true) ? out("saved. Type 'reboot' to connect.\n") : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "wifi2") && (argc == 2 || argc == 3)) {
        wifi2_cfg_t w;
        memset(&w, 0, sizeof(w));
        if (argc == 2 && !strcmp(argv[1], "-")) {
            wifi2_save(&w) ? out("backup network removed. Type 'reboot' to apply.\n") : out("ERR: save failed\n");
            return;
        }
        const char *pass = argc == 3 ? argv[2] : "";
        if (!cfg_valid_ssid(argv[1]) || !cfg_valid_pass(pass)) {
            out("ERR: SSID 1..32 bytes, password empty (open network) or 8..64 characters\n");
            return;
        }
        snprintf(w.ssid, sizeof(w.ssid), "%s", argv[1]);
        snprintf(w.pass, sizeof(w.pass), "%s", pass);
        wifi2_save(&w) ? out("saved. Type 'reboot' to apply.\n") : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "ip") && argc == 2 && !strcmp(argv[1], "dhcp")) {
        c.net.dhcp = true;
        cfg_set(&c, true) ? out("saved. Type 'reboot' to apply.\n") : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "ip") && (argc == 4 || argc == 5)) {
        uint32_t ip, mask, gw, dns = 0;
        if (!cfg_parse_ipv4(argv[1], &ip) || !cfg_parse_netmask(argv[2], &mask) || !cfg_parse_ipv4(argv[3], &gw) ||
            (argc == 5 && !cfg_parse_ipv4(argv[4], &dns))) {
            out("ERR: e.g.  ip 192.168.1.60 255.255.255.0 192.168.1.1 [192.168.1.1]\n");
            return;
        }
        const char *why = cfg_check_static(ip, mask, gw);
        if (why) {
            outf("ERR: %s\n", why);
            return;
        }
        c.net.dhcp = false;
        c.net.ip = ip;
        c.net.mask = mask;
        c.net.gw = gw;
        c.net.dns = argc == 5 ? dns : gw;
        cfg_set(&c, true) ? out("saved. Type 'reboot' to apply.\n") : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "call") && (argc == 2 || argc == 3)) {
        upcase(argv[1]);
        if (!radio_cfg_valid_callsign(argv[1])) {
            out("ERR: callsign 3..8 letters and digits, e.g.  call JA1ABC  (or  call NOCALL  to listen without one)\n");
            return;
        }
        if (argc == 3) {
            upcase(argv[2]);
            if (strlen(argv[2]) != 1 || !isalpha((unsigned char)argv[2][0])) {
                out("ERR: our module (suffix) is one letter A..Z, e.g.  call JA1ABC G\n");
                return;
            }
            c.mymod = argv[2][0];
        }
        snprintf(c.callsign, sizeof(c.callsign), "%s", argv[1]);
        cfg_set(&c, true) ? outf("saved: %s %c. Linking.\n", c.callsign, c.mymod) : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "refl") && argc >= 3 && argc <= 6) {
        upcase(argv[1]);
        upcase(argv[2]);
        if (!radio_cfg_valid_reflector(argv[1]) || strlen(argv[2]) != 1 || !isalpha((unsigned char)argv[2][0])) {
            out("ERR: e.g.  refl XRF076 B xrf076.xreflector-jp.org dextra\n");
            return;
        }
        if (argc < 4 && strcmp(c.reflector, argv[1]) != 0) {
            outf("ERR: give the address of %s too (IP or DNS name), e.g.  refl %s %c xlx.example.org\n", argv[1], argv[1],
                 argv[2][0]);
            return;
        }
        snprintf(c.reflector, sizeof(c.reflector), "%s", argv[1]);
        c.module = argv[2][0];
        if (argc >= 4) {
            if (strlen(argv[3]) > RCFG_HOST_MAX) {
                out("ERR: host name too long\n");
                return;
            }
            for (const char *h = argv[3]; *h; ++h) {
                if (!isalnum((unsigned char)*h) && *h != '.' && *h != '-') {
                    out("ERR: host is an IPv4 address or a DNS name (letters, digits, '.', '-')\n");
                    return;
                }
            }
            snprintf(c.host, sizeof(c.host), "%s", argv[3]);
        }
        if (argc >= 5) {
            if (!strcasecmp(argv[4], "dextra")) {
                c.proto = REFL_DEXTRA;
            } else if (!strcasecmp(argv[4], "dcs")) {
                c.proto = REFL_DCS;
            } else {
                out("ERR: protocol is dextra or dcs\n");
                return;
            }
            c.port = 0;
        }
        if (argc == 6) {
            uint16_t port;
            if (!cfg_parse_port(argv[5], &port)) {
                out("ERR: port 1..65535\n");
                return;
            }
            c.port = port;
        }
        cfg_set(&c, true) ? out("saved. Linking.\n") : out("ERR: save failed\n");
        show();
    } else if (!strcmp(cmd, "host") && argc == 2) {
        if (strlen(argv[1]) > RCFG_HOST_MAX) {
            out("ERR: host name too long\n");
            return;
        }
        for (const char *h = argv[1]; *h; ++h) {
            if (!isalnum((unsigned char)*h) && *h != '.' && *h != '-') {
                out("ERR: host is an IPv4 address or a DNS name (letters, digits, '.', '-')\n");
                return;
            }
        }
        snprintf(c.host, sizeof(c.host), "%s", argv[1]);
        cfg_set(&c, true) ? outf("saved: host %s. Linking.\n", c.host) : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "module") && argc == 2 && strlen(argv[1]) == 1 && isalpha((unsigned char)argv[1][0])) {
        c.module = (char)toupper((unsigned char)argv[1][0]);
        cfg_set(&c, true) ? outf("saved: module %c. Linking.\n", c.module) : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "proto") && argc == 2 && (!strcasecmp(argv[1], "dextra") || !strcasecmp(argv[1], "dcs"))) {
        c.proto = !strcasecmp(argv[1], "dcs") ? REFL_DCS : REFL_DEXTRA;
        c.port = 0;
        cfg_set(&c, true) ? out("saved. Linking.\n") : out("ERR: save failed\n");
    } else if (!strcmp(cmd, "relink")) {
        cfg_request_relink();
        out("linking again\n");
    } else if (!strcmp(cmd, "vol") && argc == 2) {
        int v = atoi(argv[1]);
        if (v < 0 || v > VOLUME_MAX) {
            out("ERR: volume 0..20\n");
            return;
        }
        status_set_muted(false);
        cfg_set_volume(v, true);
        outf("volume %d\n", v);
    } else if (!strcmp(cmd, "mute")) {
        status_set_muted(true);
    } else if (!strcmp(cmd, "unmute")) {
        status_set_muted(false);
    } else if (!strcmp(cmd, "mic") && argc <= 2) {
        if (!tx_available()) {
            out("this build has no microphone input\n");
        } else if (argc == 2) {
            char *end;
            long v = strtol(argv[1], &end, 10);
            if (*end || v < TX_MIC_DB_MIN || v > TX_MIC_DB_MAX) {
                outf("ERR: mic gain %d..%d dB\n", TX_MIC_DB_MIN, TX_MIC_DB_MAX);
                return;
            }
            tx_set_mic_db((int)v) ? outf("mic gain %+ld dB\n", v) : out("ERR: save failed\n");
        } else {
            outf("mic gain %+d dB\n", tx_mic_db());
            mic_test();
        }
    } else if (!strcmp(cmd, "micrec")) {
        if (!tx_available()) {
            out("this build has no microphone input\n");
        } else {
            tx_rec_arm() ? out("hold PTT and speak (mictest raw/codec works too); then type  micdump\n")
                         : out("ERR: no memory\n");
        }
    } else if (!strcmp(cmd, "micdump")) {
        tx_rec_dump(out);
    } else if (!strcmp(cmd, "echodump") && argc == 2 && (!strcmp(argv[1], "on") || !strcmp(argv[1], "off"))) {
        echo_enable(!strcmp(argv[1], "on"));
        outf("echo recording %s\n", echo_enabled() ? "on (the next transmission and its echo)" : "off");
    } else if (!strcmp(cmd, "echodump")) {
        echo_dump(out);
    } else if (!strcmp(cmd, "micproc") && argc <= 2) {
        if (argc == 2 && (!isdigit((unsigned char)argv[1][0]) || !tx_set_mic_proc(atoi(argv[1])))) {
            out("ERR: micproc 1 or 0\n");
        } else {
            outf("microphone processing %s\n", tx_mic_proc() ? "1 (noise reduction, EQ, AGC)" : "0 (high-pass + micgate)");
        }
    } else if (!strcmp(cmd, "micvoice") && argc <= 2) {
        if (argc == 2 && (!isdigit((unsigned char)argv[1][0]) || !tx_set_mic_voice(atoi(argv[1])))) {
            out("ERR: micvoice 0..3\n");
        } else {
            outf("encoder voicing level %d\n", tx_mic_voice());
        }
    } else if (!strcmp(cmd, "micos") && argc <= 2) {
        if (argc == 2 && !tx_set_mic_os(atoi(argv[1]))) {
            out("ERR: micos 1, 2 or 4\n");
        } else {
            outf("ADC oversampling x%d now%s\n", tx_mic_os(), argc == 2 ? "; the new value works after 'reboot'" : "");
        }
    } else if (!strcmp(cmd, "micgate") && argc <= 2) {
        if (!tx_available()) {
            out("this build has no microphone input\n");
            return;
        }
        if (argc == 2) {
            long v = 0;
            if (strcmp(argv[1], "off")) {
                char *end;
                v = strtol(argv[1], &end, 10);
                if (*end || v < TX_GATE_DB_MIN || v > TX_GATE_DB_MAX) {
                    outf("ERR: micgate %d..%d (dBFS) or off\n", TX_GATE_DB_MIN, TX_GATE_DB_MAX);
                    return;
                }
            }
            if (!tx_set_gate_db((int)v)) {
                out("ERR: save failed\n");
                return;
            }
        }
        tx_gate_db() ? outf("noise gate %d dBFS\n", tx_gate_db()) : out("noise gate off\n");
    } else if (!strcmp(cmd, "mictest") && argc <= 2) {
        if (!tx_available()) {
            out("this build has no microphone input\n");
            return;
        }
        if (argc == 2) {
            if (!strcmp(argv[1], "raw")) {
                tx_set_monitor(TX_MON_RAW);
            } else if (!strcmp(argv[1], "codec")) {
                tx_set_monitor(TX_MON_CODEC);
            } else if (!strcmp(argv[1], "off")) {
                tx_set_monitor(TX_MON_OFF);
            } else {
                out("ERR: mictest raw | codec | off\n");
                return;
            }
        }
        static const char *const names[] = { "off (PTT transmits)", "raw: PTT plays the microphone here, nothing is sent",
                                              "codec: PTT plays the microphone through the AMBE codec here, nothing is sent" };
        outf("mictest %s\n", names[tx_monitor()]);
    } else if (!strcmp(cmd, "txmsg") && argc == 2) {
        const char *m = strcmp(argv[1], "-") ? argv[1] : "";
        if (strlen(m) > 20) {
            out("ERR: at most 20 characters (use \"quotes\" for spaces)\n");
            return;
        }
        for (const char *q = m; *q; ++q) {
            if (*q < 0x20 || *q > 0x7E) {
                out("ERR: letters, digits and signs only\n");
                return;
            }
        }
        tx_set_message(m) ? outf("message \"%s\"\n", m) : out("ERR: save failed\n");
#if CONFIG_XR_ES8388
    } else if (!strcmp(cmd, "esmic") && argc == 2 && (!strcmp(argv[1], "jack") || !strcmp(argv[1], "headset"))) {
        bool hs = !strcmp(argv[1], "headset");
        es8388_set_mic(hs ? ES_MIC_HEADSET : ES_MIC_JACK) ? outf("microphone: %s\n", argv[1]) : out("ERR: no answer\n");
    } else if (!strcmp(cmd, "esgain") && argc <= 2) {
        if (argc == 2) {
            int g = atoi(argv[1]);
            if (!es8388_set_mic_gain(g)) {
                out("ERR: esgain 0..8\n");
            }
        }
        outf("ES8388 mic preamp %d = +%d dB%s\n", es8388_mic_gain(), es8388_mic_gain() * 3,
             es8388_present() ? "" : " (ES8388 not found)");
#endif
    } else if (!strcmp(cmd, "i2cscan")) {
        uint8_t f[16];
        int n = i2c_bus_scan(f, 16);
        outf("SDA GPIO %d = %d, SCL GPIO %d = %d (1 = idle high, 0 = stuck low: wiring or power)\n", CONFIG_XR_I2C_SDA,
             gpio_get_level(CONFIG_XR_I2C_SDA), CONFIG_XR_I2C_SCL, gpio_get_level(CONFIG_XR_I2C_SCL));
        if (n < 0) {
            out("ERR: no I2C bus\n");
        } else {
            for (int i = 0; i < n; ++i) {
                outf("  0x%02x%s\n", f[i], f[i] == 0x10 ? " ES8388" : f[i] == 0x33 ? " Module Audio controller"
                                          : f[i] == 0x3c || f[i] == 0x3d ? " OLED" : "");
            }
            outf("%d device(s)\n", n);
        }
#if CONFIG_XR_ES8388
    } else if (!strcmp(cmd, "esinit")) {
        es8388_start() ? out("ES8388 ready\n") : out("ERR: ES8388 does not answer (try i2cscan)\n");
#endif
    } else if (!strcmp(cmd, "beep")) {
        player_push_beep();
    } else if (!strcmp(cmd, "crash")) {
        if (argc == 2 && !strcasecmp(argv[1], "clear")) {
            crashinfo_clear();
            out("crash record erased\n");
        } else {
            crashinfo_print(out);
        }
    } else if (!strcmp(cmd, "reboot")) {
        out("rebooting\n");
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_restart();
    } else if (!strcmp(cmd, "factory")) {
        radio_cfg_erase();
        out("settings erased, rebooting\n");
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_restart();
    } else {
        out("? type 'help'\n");
    }
}

static void console_task(void *arg)
{
    (void)arg;
    static char line[160];
    vTaskDelay(pdMS_TO_TICKS(500));
    out("\n=== XLX radio " XR_EDITION " (D-STAR reflector radio) ===  type 'help'\n");
    radio_cfg_t c;
    cfg_get(&c);
    if (!c.net.ssid[0]) {
        out("Wi-Fi is not set:  wifi <SSID> <password>  then  reboot\n");
    }
    if (!c.callsign[0]) {
        out("Callsign is not set:  call <CALLSIGN>  (or  call NOCALL)\n");
    }
    for (;;) {
        if (readline("xlx> ", line, sizeof(line)) > 0) {
            execute(line);
        }
    }
}

bool console_start(void)
{
    if (!io_init()) {
        ESP_LOGE("console", "console port driver setup failed");
        return false;
    }
    return xTaskCreatePinnedToCore(console_task, "console", 6144, NULL, 3, NULL, 0) == pdPASS;
}
