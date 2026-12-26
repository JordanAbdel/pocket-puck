#pragma once
#include "lvgl.h"
#include "protocol.h"
/* The screens beside the globe. Used by ui.c only; everything here runs with the display lock held.
 *
 *              settings
 *   chats   -   globe           (swipe between them) */
lv_obj_t *pages_init(lv_obj_t *scr); /* returns the globe's page, to draw on */
void pages_state(puck_state_t st);
void pages_home(bool animate);
bool pages_at_home(void);            /* false while another page shows, even partly */
