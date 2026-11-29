/* XLX radio: stays linked to one D-STAR reflector module and plays what it hears, like a radio.
 *
 *   Wi-Fi --UDP--> link task (DExtra / DCS, dstar_pc/refl.c) --frames--> player task (jitter buffer,
 *   mbelib-neo AMBE decoder, I2S D/A) --> speaker;  UI task: SSD1306 + rotary encoder;  console: settings.
 *
 * Receive only: the firmware never sends voice to the reflector (only link, keepalive and unlink packets,
 * which carry the callsign set with  call <CALLSIGN>). */
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "console.h"
#include "link.h"
#include "player.h"
#include "radio_cfg.h"
#include "status.h"
#include "ui.h"
#include "wifi_net.h"

static const char *TAG = "main";

void app_main(void)
{
    static radio_cfg_t cfg;
    if (!radio_cfg_init()) {
        ESP_LOGE(TAG, "NVS init failed");
    }
    if (!radio_cfg_load(&cfg)) {
        ESP_LOGI(TAG, "no saved settings: using the defaults");
    }
    status_init(&cfg);

    if (!player_start()) {
        ESP_LOGE(TAG, "player (I2S / decoder) failed to start");
    }
    ui_start();
    console_start();
    if (!wifi_net_start(&cfg.net)) {
        ESP_LOGE(TAG, "Wi-Fi failed to start");
    }
    link_start();
}
