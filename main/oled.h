#pragma once
/* Minimal SSD1306 128x64 I2C driver with a 5x7 font (6x8 cells: 21 columns x 8 rows, or 2x size). */
#include <stdbool.h>
#include <stdint.h>

bool oled_init(int sda, int scl);          /* false = no display found (the radio works without one) */
bool oled_present(void);
void oled_clear(void);
void oled_text(int col, int row, const char *s);          /* 6x8 cells */
void oled_text2x(int col, int row, const char *s);        /* 12x16 cells: col 0..9, row 0..6 (two text rows) */
void oled_bar(int row, int width_px);                     /* filled bar on a text row, 0..128 px */
void oled_flush(void);
