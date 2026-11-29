#pragma once
#include <stdbool.h>

/* Starts the reflector link task: link (DExtra or DCS), keepalives, relink on silence or settings change,
 * and hands the received voice frames to the player. Receive only: it never transmits voice. */
bool link_start(void);
