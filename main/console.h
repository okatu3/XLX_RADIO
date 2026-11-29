#pragma once
#include <stdbool.h>

/* Setup console on the serial port (the same port as the log): Wi-Fi, callsign, reflector, volume.
 * Settings are saved to flash as soon as they are entered. Type "help". */
bool console_start(void);
