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
        .master.clk_speed = 400000,
    };
    if (i2c_param_config(I2C_BUS_PORT, &ic) != ESP_OK ||
        i2c_driver_install(I2C_BUS_PORT, I2C_MODE_MASTER, 0, 0, 0) != ESP_OK) {
        return false;
    }
    s_state = 1;
    return true;
}
