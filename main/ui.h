#pragma once
#include <stdbool.h>

/* Display (SSD1306, optional) and the rotary encoder with push switch (optional).
 *   turn          volume
 *   short press   mute on / off
 *   long press    choose the reflector module (turn A..Z, press = link to it, long press = cancel) */
bool ui_start(void);
