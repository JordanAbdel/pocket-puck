#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/* Joins whichever remembered network is in range, and finds and joins new ones from the
 * settings page. A new network is remembered only once it has let the puck in. */
#define WIFI_SEEN_MAX 12

typedef struct {
    char ssid[33];
    int8_t rssi;            /* 0 = remembered or being joined, but not in the last scan */
    bool open, unsupported; /* unsupported: needs a user name (802.1X) or uses WEP */
    bool saved;
    enum { WIFI_NOT_JOINED, WIFI_JOINING, WIFI_JOINED, WIFI_BAD_PASSWORD, WIFI_FAILED } status;
} wifi_seen_t;

/* Called from the Wi-Fi task when the list or the connection changes. */
typedef void (*wifi_changed_cb_t)(const wifi_seen_t *seen, int n, bool scanning);

esp_err_t wifi_start(wifi_changed_cb_t changed); /* changed may be NULL */
void wifi_scan(void);
void wifi_join(const char *ssid, const char *pass); /* pass NULL = the remembered one, or none */
void wifi_save_if_needed(void); /* writes flash: only from a task whose stack is in internal RAM */
bool wifi_up(void);
uint32_t wifi_generation(void);          /* goes up each time the puck gets an address */
void wifi_name(char *out, size_t len);   /* the network in use; empty when none */
void wifi_ip(char *out, size_t len);
int wifi_rssi(void);
void wifi_set_low_latency(bool on); /* power save off while a turn is running */
