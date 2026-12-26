#pragma once
#include <stdbool.h>
#include "esp_err.h"

/* Everything that tools/chatgpt_setup.py writes over USB, and what the puck changes itself. */
typedef struct {
    char wifi_ssid[33];    /* only on its way in from USB setup: moves to g_nets at start-up */
    char wifi_pass[65];
    char client_id[128];   /* the ID OpenAI issued to this puck at the first sign-in */
    char host_id[64];      /* urn:uuid:..., this puck's own, the same for every sign-in */
    char refresh[2048];    /* ChatGPT refresh token: replaced at every refresh, good for 30 days */
    char model[64];
    char stt_url[160];     /* any OpenAI-compatible speech-to-text address */
    char stt_key[256];
    char stt_model[64];
    char place[64];        /* a town, for weather and the like; may be empty */
    char tz[64];           /* POSIX time zone */
    char voice[16];
} gadget_settings_t;

extern gadget_settings_t g_settings;

/* Remembered Wi-Fi networks, the last one used first. Once Wi-Fi runs, wifi.c guards them. */
#define WIFI_NETS 8
typedef struct {
    char ssid[33];
    char pass[65];
} wifi_net_t;
extern wifi_net_t g_nets[WIFI_NETS];
extern int g_nnets;
esp_err_t settings_save_nets(const wifi_net_t *nets, int n); /* writes flash, as below */

/* Speaker volume and screen brightness, 0..100. Saving writes flash: call it only from a
 * task whose stack is in internal RAM. */
extern int g_volume, g_brightness;
void settings_save_levels(void); /* and the voice */

esp_err_t settings_load(void);
esp_err_t settings_set(const char *key, const char *value);
esp_err_t settings_wipe(void); /* everything on the puck: sign-in, keys, Wi-Fi, conversations */
void settings_console_start(void);
