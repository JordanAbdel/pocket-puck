#pragma once
#include <stdint.h>
#include "protocol.h"

/* The puck's character: the JARVIS globe from Roamies, as LED dots
 * (see character.c). No ESP-IDF calls in here, so firmware/ui_sim renders the same code on the Mac. */
void character_init(uint32_t now_ms);
void character_set_state(puck_state_t st);
/* Advances the animation. level is 0..1: mic while listening, speaker while speaking. */
void character_update(uint32_t now_ms, float level);
/* Works out the next picture, w x h pixels in LED cells of 8, globe radius in cells.
 * character_row then paints any row of it, w pixels of RGB565, as often as needed. */
void character_prepare(int w, int h, float rad_cells);
void character_row(uint16_t *out, int y);
