#pragma once
/* Echo check: keeps the AMBE frames of our last transmission and of the next stream received within 15 s
 * (an echo/parrot), compares them when that stream ends and logs how many came back unchanged. `echodump`
 * prints the received frames in hex so they can be decoded and listened to on a PC. Link task only. */
#include <stdbool.h>
#include <stdint.h>

/* Off by default (RAM is short on the plain ESP32): "echodump on" in the console. */
void echo_enable(bool on);
bool echo_enabled(void);

void echo_tx_start(void);
void echo_tx_frame(const uint8_t ambe[9]);
void echo_tx_end(void);
void echo_rx_start(void);
void echo_rx_lost(unsigned n);
void echo_rx_frame(const uint8_t ambe[9]);
void echo_rx_end(void);

/* Console: print the frames (sent and received) of the last echo. */
void echo_dump(void (*out)(const char *line));
