#pragma once
#include <stdbool.h>

/* Starts the reflector link task: link (DExtra or DCS), keepalives, relink on silence or settings change,
 * hands the received voice frames to the player, and sends our own voice (tx.c) while PTT is held. */
bool link_start(void);
