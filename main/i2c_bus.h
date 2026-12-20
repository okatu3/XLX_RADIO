#pragma once
/* The one I2C bus (OLED SDA/SCL pins): the OLED and the ES8388 codec with its Module Audio controller share it. */
#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c.h"

#define I2C_BUS_PORT I2C_NUM_0

bool i2c_bus_init(void);
int i2c_bus_scan(uint8_t found[], int max);   /* addresses that answer; -1 = no bus */   /* idempotent; false when the pins are not set (-1) or the driver fails */
