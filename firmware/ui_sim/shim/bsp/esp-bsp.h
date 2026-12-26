#pragma once
#include <stdbool.h>
#include <stdint.h>
static inline bool bsp_display_lock(uint32_t ms) { (void)ms; return true; }
static inline void bsp_display_unlock(void) {}
int bsp_display_brightness_set(int percent);
