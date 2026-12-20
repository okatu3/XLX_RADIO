# ambe_codec.c (+ a mutex: encoder and decoder run in two tasks here), wifi_net.c, cfg_parse.c (+ headers), dstar.c and refl.c come unchanged from okatu3/esp32-ambeserver
# (main/, vradio/, dstar_pc/ of its v2 branch); mbelib-neo is in components/mbelib_neo.
idf_component_register(
    SRCS "main.c" "radio_cfg.c" "status.c" "link.c" "player.c" "oled.c" "ui.c" "console.c"
         "ambe_codec.c" "wifi_net.c" "cfg_parse.c" "dstar.c" "refl.c" "tx.c" "dsp.c" "crashinfo.c" "echo_check.c" "i2c_bus.c" "es8388.c" "audio_pre.c" "noise_reduce.c"
    INCLUDE_DIRS "."
    REQUIRES mbelib_neo driver esp_adc espcoredump esp_timer nvs_flash esp_wifi esp_netif esp_event lwip esp_system vfs
)
