#pragma once
#include <stdbool.h>

typedef enum { BTN_TALK = 0, BTN_AUX, BTN_COUNT } button_t;
typedef enum { BTN_NONE = 0, BTN_PRESSED, BTN_RELEASED } button_event_t;

void buttons_init(void);
bool buttons_held(button_t b);
button_event_t buttons_poll(button_t b); /* call every 10 ms */
