#pragma once
#include "lvgl.h"

/* Starts the screen, touch and LVGL for the AMOLED 1.8 (see display.c). */
lv_display_t *display_start(void);
lv_indev_t *display_touch(void);
/* Paints an area without LVGL: row(out, y) fills one row of w pixels, y from first_row.
 * Call with LVGL's lock held (or from its timers). x, y, w and h must be even. */
void display_send(int x, int y, int w, int h, int first_row, void (*row)(uint16_t *out, int y));
