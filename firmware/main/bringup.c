/* Phase 2 bring-up: each part of the board tested on its own.
 * Tap BOOT within 5 s of start-up to get here.
 * A short BOOT press moves to the next page. Every result is also printed on the USB serial log. */
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "audio.h"
#include "bringup.h"
#include "buttons.h"
#include "display.h"
#include "pmu.h"
#include "protocol.h"
#include "settings.h"
#include "wifi.h"

static const char *TAG = "bringup";

#define TEST_MAGIC 0x54455354
static RTC_NOINIT_ATTR uint32_t s_request; /* survives a restart, random after power-on */

void bringup_restart(void)
{
    while (buttons_held(BTN_AUX)) vTaskDelay(pdMS_TO_TICKS(20)); /* never restart with BOOT down */
    s_request = TEST_MAGIC;
    esp_restart();
}

bool bringup_requested(void)
{
    bool yes = s_request == TEST_MAGIC && esp_reset_reason() == ESP_RST_SW;
    s_request = 0;
    return yes;
}

enum { P_HELLO, P_TOUCH, P_BUTTONS, P_AUDIO, P_WIFI, P_COUNT };
static const char *const TITLES[P_COUNT] = {"1 Screen", "2 Touch", "3 Buttons", "4 Audio loopback",
                                            "5 Wi-Fi"};

static lv_obj_t *s_title, *s_body, *s_bar, *s_dot, *s_bars;
static int s_page = -1;

#define LOOP_SECONDS 5
static int16_t *s_rec;
static volatile size_t s_rec_n;
static volatile bool s_recording;

static void rec_cb(const int16_t *pcm, size_t n, void *ctx)
{
    size_t cap = PROTO_RATE * LOOP_SECONDS;
    if (!s_recording) return;
    if (s_rec_n + n > cap) n = cap - s_rec_n;
    memcpy(s_rec + s_rec_n, pcm, n * 2);
    s_rec_n += n;
}

static void build(void)
{
    bsp_display_lock(UINT32_MAX);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_scrollable(scr, false);

    s_bars = lv_obj_create(scr); /* colour bars for the screen test */
    lv_obj_set_size(s_bars, 300, 60);
    lv_obj_align(s_bars, LV_ALIGN_CENTER, 0, -100);
    lv_obj_set_style_border_width(s_bars, 0, 0);
    lv_obj_set_style_pad_all(s_bars, 0, 0);
    lv_obj_set_style_bg_opa(s_bars, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_column(s_bars, 0, 0); /* the theme's gaps made the row too wide: a scrollbar showed */
    lv_obj_set_scrollable(s_bars, false);
    lv_obj_set_flex_flow(s_bars, LV_FLEX_FLOW_ROW);
    static const uint32_t cols[] = {0xFFFFFF, 0xFFFF00, 0x00FFFF, 0x00FF00, 0xFF00FF, 0xFF0000, 0x0000FF};
    for (int i = 0; i < 7; i++) {
        lv_obj_t *b = lv_obj_create(s_bars);
        lv_obj_set_size(b, 300 / 7, 60);
        lv_obj_set_style_radius(b, 0, 0);
        lv_obj_set_style_border_width(b, 0, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(cols[i]), 0);
    }

    s_title = lv_label_create(scr);
    lv_obj_set_style_text_font(s_title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_title, lv_color_hex(0xD97757), 0);
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 60);

    s_body = lv_label_create(scr);
    lv_obj_set_width(s_body, 330);
    lv_obj_set_style_text_align(s_body, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_body, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_body, lv_color_white(), 0);
    lv_label_set_long_mode(s_body, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_align(s_body, LV_ALIGN_CENTER, 0, 30);

    s_bar = lv_bar_create(scr);
    lv_obj_set_size(s_bar, 260, 16);
    lv_obj_align(s_bar, LV_ALIGN_BOTTOM_MID, 0, -80);
    lv_bar_set_range(s_bar, 0, 100);

    s_dot = lv_obj_create(scr);
    lv_obj_set_size(s_dot, 40, 40);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_dot, lv_color_hex(0x5B9BFF), 0);
    lv_obj_set_style_border_width(s_dot, 0, 0);
    bsp_display_unlock();
}

static void show_page(int p)
{
    s_page = p;
    bsp_display_lock(UINT32_MAX);
    lv_label_set_text(s_title, TITLES[p]);
    lv_obj_set_hidden(s_bars, p != P_HELLO);
    lv_obj_set_hidden(s_bar, p != P_AUDIO);
    lv_obj_set_hidden(s_dot, p != P_TOUCH);
    bsp_display_unlock();
    ESP_LOGI(TAG, "page %s", TITLES[p]);
    if (p == P_AUDIO) audio_beep(440, 300);
}

static void set_body(const char *fmt, ...)
{
    static char text[400], last[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (strcmp(text, last) == 0) return;
    strcpy(last, text);
    bsp_display_lock(UINT32_MAX);
    lv_label_set_text(s_body, text);
    bsp_display_unlock();
}

void bringup_run(void)
{
    ESP_LOGI(TAG, "bring-up mode");
    s_rec = heap_caps_malloc(PROTO_RATE * LOOP_SECONDS * 2, MALLOC_CAP_SPIRAM);
    audio_mic_set_cb(rec_cb, NULL);
    build();
    while (buttons_held(BTN_AUX)) vTaskDelay(pdMS_TO_TICKS(20));
    show_page(P_HELLO);
    bool wifi_started = false;
    lv_indev_t *touch = display_touch();

    for (;;) {
        if (buttons_poll(BTN_AUX) == BTN_PRESSED) show_page((s_page + 1) % P_COUNT);
        button_event_t talk = buttons_poll(BTN_TALK);

        switch (s_page) {
        case P_HELLO:
            set_body("Hello.\n368 x 448 AMOLED\nPSRAM free %u KB\n\nBOOT = next test",
                     (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
            break;
        case P_TOUCH: {
            lv_point_t pt = {0};
            bool pressed = false;
            if (touch) {
                bsp_display_lock(UINT32_MAX);
                lv_indev_get_point(touch, &pt);
                pressed = lv_indev_get_state(touch) == LV_INDEV_STATE_PRESSED;
                if (pressed) lv_obj_set_pos(s_dot, pt.x - 20, pt.y - 20);
                bsp_display_unlock();
            }
            set_body(touch ? (pressed ? "x %d  y %d" : "Touch the screen\n(last x %d  y %d)") : "No touch device",
                     (int)pt.x, (int)pt.y);
            break;
        }
        case P_BUTTONS: {
            int pct = pmu_battery_percent();
            set_body("PWR (talk): %s\nBOOT: next page\n\nBattery: %s%d%%%s", buttons_held(BTN_TALK) ? "HELD" : "up",
                     pct < 0 ? "none " : "", pct < 0 ? 0 : pct, pmu_charging() ? ", charging" : "");
            if (talk == BTN_PRESSED) pmu_set_key_shutdown(false);
            if (talk == BTN_RELEASED) pmu_set_key_shutdown(true);
            break;
        }
        case P_AUDIO:
            if (talk == BTN_PRESSED) {
                audio_play_flush();
                s_rec_n = 0;
                s_recording = true;
                pmu_set_key_shutdown(false);
            } else if (talk == BTN_RELEASED && s_recording) {
                s_recording = false;
                pmu_set_key_shutdown(true);
                ESP_LOGI(TAG, "loopback: %u samples", (unsigned)s_rec_n);
                audio_play_write(s_rec, s_rec_n * 2, 6000);
            }
            set_body(s_recording ? "Recording... %u.%u s" : "Hold PWR and speak.\nRelease to hear it back.\n(last %u.%u s)",
                     (unsigned)(s_rec_n / PROTO_RATE), (unsigned)(s_rec_n % PROTO_RATE * 10 / PROTO_RATE));
            bsp_display_lock(UINT32_MAX);
            lv_bar_set_value(s_bar, audio_mic_level() * 100 / 12000 > 100 ? 100 : audio_mic_level() * 100 / 12000,
                             LV_ANIM_OFF);
            bsp_display_unlock();
            break;
        case P_WIFI:
            if (!g_nnets) {
                set_body("No Wi-Fi set.\nAdd one in Settings.");
                break;
            }
            if (!wifi_started) {
                wifi_started = true;
                wifi_start(NULL);
            }
            if (wifi_up()) {
                char ip[20], name[33];
                wifi_name(name, sizeof(name));
                wifi_ip(ip, sizeof(ip));
                set_body("Connected to\n%s\n%s\nSignal %d dBm", name, ip, wifi_rssi());
            } else {
                set_body("Connecting...");
            }
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}
