#include "i2c_bus.h"

#include "sdkconfig.h"

bool i2c_bus_init(void)
{
    static int s_state;                   /* 0 = not tried, 1 = up, -1 = failed */
    if (s_state) {
        return s_state > 0;
    }
    s_state = -1;
    if (CONFIG_XR_I2C_SDA < 0 || CONFIG_XR_I2C_SCL < 0) {
        return false;
    }
    i2c_config_t ic = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = CONFIG_XR_I2C_SDA,
        .scl_io_num = CONFIG_XR_I2C_SCL,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = 100000,       /* jumper wires and only the internal pull-ups: 400 kHz was unreliable */
    };
    if (i2c_param_config(I2C_BUS_PORT, &ic) != ESP_OK ||
        i2c_driver_install(I2C_BUS_PORT, I2C_MODE_MASTER, 0, 0, 0) != ESP_OK) {
        return false;
    }
    s_state = 1;
    return true;
}

int i2c_bus_scan(uint8_t found[], int max)
{
    if (!i2c_bus_init()) {
        return -1;
    }
    int n = 0;
    for (uint8_t a = 0x08; a < 0x78; ++a) {
        uint8_t z = 0;
        if (i2c_master_write_to_device(I2C_BUS_PORT, a, &z, 0, pdMS_TO_TICKS(20)) == ESP_OK && n < max) {
            found[n++] = a;
        }
    }
    return n;
}
