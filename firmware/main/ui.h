#pragma once
#include <stdbool.h>
#include "protocol.h"

/* The 1.8 board's screen, portrait. */
#define UI_W 368
#define UI_H 448
#define UI_BTN_DY 136 /* Allow / No buttons, below the centre */

void ui_init(void);                                 /* after bsp_display_start() */
void ui_set_state(puck_state_t st, const char *word); /* word NULL = the state's own */
void ui_set_caption(const char *text);              /* what was heard / said */
void ui_set_battery(int percent, bool charging);    /* percent < 0 = on USB, no battery */
void ui_set_clock(int secs);                        /* seconds since midnight; it then keeps time itself */
void ui_set_brightness(int percent);                /* the "on" level; dimming still applies */
void ui_set_mic_open(bool open);                    /* mic icon at the top while the mic is live */
puck_state_t ui_state(void);

/* ---- the pages beside the globe (pages.c) ---- */
#define UI_ITEMS 12
#define UI_ID_LEN 40
#define UI_VOICES 4
typedef struct {
    char id[UI_ID_LEN];
    char name[84];
    char sub[72];
    bool on;        /* the one in use */
} ui_item_t;
void ui_set_chats(const ui_item_t *items, int n);
void ui_set_levels(int volume, int brightness);
void ui_add_voice(const char *name, bool first);
void ui_set_voice(const char *name);
typedef struct {
    char id[33];     /* the network's exact name */
    char name[33];   /* as the font can show it */
    char sub[40];
    enum { UI_NET_JOIN, UI_NET_ASK, UI_NET_NONE } tap; /* join at once, ask for the password, or nothing */
    uint32_t dot;
} ui_net_t;
void ui_set_networks(const ui_net_t *nets, int n, bool scanning, const char *using_name); /* "" = not connected */

/* What was touched. The app polls this, so the screen never waits for the network. */
typedef enum { UI_ACT_LIST_CHATS, UI_ACT_OPEN_CHAT, UI_ACT_NEW_CHAT, UI_ACT_VOICE, UI_ACT_VOLUME, UI_ACT_BRIGHTNESS,
               UI_ACT_WIFI_SCAN, UI_ACT_WIFI_JOIN /* value 1: text is the password */, UI_ACT_POWER_OFF } ui_action_kind_t;
typedef struct {
    ui_action_kind_t kind;
    char id[UI_ID_LEN];
    char text[65];
    int value;
} ui_action_t;
bool ui_next_action(ui_action_t *out);
void ui_power_off_failed(void);

/* A yes/no question over the whole screen. Only a touch on Allow says yes. */
typedef enum { UI_CONFIRM_PENDING = 0, UI_CONFIRM_ALLOW, UI_CONFIRM_DENY } ui_confirm_t;
void ui_confirm_show(const char *title, const char *detail, int timeout_s);
void ui_confirm_hide(void);
bool ui_confirm_open(void);
ui_confirm_t ui_confirm_result(void); /* reads and clears the answer */

/* Dims after 30 s idle and turns the screen off after 2 min; ui_wake() undoes it. */
void ui_wake(void);
void ui_power_tick(void); /* call about once a second */
