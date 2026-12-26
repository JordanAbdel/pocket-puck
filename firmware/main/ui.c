/* Everything on the puck's 368 x 448 screen: the character, captions, the mic icon,
 * battery, and the Allow / No question. Also builds on the Mac (firmware/ui_sim). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "lvgl.h"
#include "src/lvgl_private.h" /* the globe paints into the strip being drawn */
#include "audio.h"
#ifdef ESP_PLATFORM
#include "display.h"
#endif
#include "character.h"
#include "pages.h"
#include "ui.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#endif

static const char *TAG = "ui";

#define FACE_CX (UI_W / 2)
#define FACE_CY 182
#define FACE_BOX 304        /* the globe's picture, redrawn every frame */
#define FACE_X (FACE_CX - FACE_BOX / 2)
#define FACE_Y (FACE_CY - FACE_BOX / 2)
#define FACE_CLEAR 24       /* rows of it that the clock and icons may cover (one LVGL strip); nothing covers the rest */
#define FACE_RAD 14.0f      /* globe radius in cells */
#define CAP_Y 372           /* caption, below the state word */
#define CAP_Y_ALONE 342     /* and without one: room for three lines */
#define FADE_MS 220
#ifdef ESP_PLATFORM
#define TICK_MS 2           /* looks often, so frames start on time */
#else
#define TICK_MS 33
#endif
#define KEEP_REPLY_MS 8000
#define BRIGHT_DIM 15
#define DIM_AFTER_MS 30000
#define OFF_AFTER_MS 120000
#define CONFIRM_ARM_MS 700  /* ignore touches already on their way when the question appears */

static const char *const WORDS[PUCK_STATE_COUNT] = {
    [PUCK_BOOT] = "Starting", [PUCK_OFFLINE] = "Offline", [PUCK_IDLE] = "",
    [PUCK_LISTENING] = "Listening", [PUCK_THINKING] = "Thinking", [PUCK_SPEAKING] = "",
    [PUCK_ACTING] = "Working", [PUCK_ERROR] = "Problem",
};

static lv_obj_t *s_face, *s_word, *s_caption, *s_battery, *s_mic;
static lv_obj_t *s_panel, *s_ptitle, *s_pdetail, *s_parc;
static lv_timer_t *s_timer;
static lv_obj_t *s_capbox, *s_clock, *s_wifi;
static int s_bright_on = 80;
static int s_clock_at = -1;    /* seconds since midnight at s_clock_tick */
static uint32_t s_clock_tick;
static uint32_t s_hint_at;     /* when to swap the last reply for the hint; 0 = no */
static puck_state_t s_state = PUCK_BOOT;
static uint32_t s_active_at, s_ask_at, s_ask_ms;
static int s_bright = 80;
static volatile bool s_asking;
static volatile ui_confirm_t s_answer;

/* ---------- character ---------- */

static void answer(ui_confirm_t a)
{
    if (!s_asking) return;
    s_asking = false;
    s_answer = a;
    lv_obj_set_hidden(s_panel, true);
}

static void next_face(void)
{
    float level = s_state == PUCK_LISTENING ? audio_mic_level() / 12000.0f
                : s_state == PUCK_SPEAKING  ? audio_play_level() / 16000.0f : 0;
    character_update(lv_tick_get(), level);
    character_prepare(FACE_BOX, FACE_BOX, FACE_RAD);
}

#ifdef ESP_PLATFORM
/* Core 0 works out the next globe in the gap after core 1 has sent this one. s_ready is
 * held by whichever of the two is using the globe's data. */
static SemaphoreHandle_t s_go, s_ready;
static bool s_shown; /* this globe has been sent: time for the next */
#define FACE_LOCK() xSemaphoreTake(s_ready, portMAX_DELAY)
#define FACE_UNLOCK() xSemaphoreGive(s_ready)

static void face_task(void *arg)
{
    for (;;) {
        xSemaphoreTake(s_go, portMAX_DELAY);
        next_face();
        FACE_UNLOCK();
    }
}

static void on_refreshed(lv_event_t *e)
{
    if (!s_shown) return;
    s_shown = false;
    FACE_LOCK();
    xSemaphoreGive(s_go);
}
#else
#define FACE_LOCK()
#define FACE_UNLOCK()
#endif

/* The globe is painted row by row straight into the strip LVGL is about to send, so there is
 * no picture of it in slow PSRAM to write and read back. Labels over it still work as usual. */
static void face_event(lv_event_t *e)
{
    lv_area_t box;
    lv_obj_get_coords(s_face, &box);
    if (lv_event_get_code(e) == LV_EVENT_COVER_CHECK) { /* opaque: nothing below needs drawing */
        lv_cover_check_info_t *info = lv_event_get_param(e);
        if (info->res != LV_COVER_RES_MASKED)
            info->res = lv_area_is_in(info->area, &box, 0) ? LV_COVER_RES_COVER : LV_COVER_RES_NOT_COVER;
        return;
    }
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    if (!lv_area_intersect(&a, &layer->_clip_area, &box)) return;
    while (layer->draw_task_head) { /* finish what lies below first */
        lv_draw_dispatch_wait_for_request();
        lv_draw_dispatch();
    }
    FACE_LOCK();
    static uint16_t row[FACE_BOX];
    int left = a.x1 - box.x1, n = lv_area_get_width(&a);
    for (int y = a.y1; y <= a.y2; y++) {
        uint16_t *out = lv_draw_buf_goto_xy(layer->draw_buf, a.x1 - layer->buf_area.x1, y - layer->buf_area.y1);
        if (n == FACE_BOX) {
            character_row(out, y - box.y1);
        } else { /* partly off the screen during a swipe */
            character_row(row, y - box.y1);
            memcpy(out, row + left, n * 2);
        }
    }
    FACE_UNLOCK();
}

static void show_hint(void);

static void show_clock(uint32_t now)
{
    static int shown = -1;
    if (s_clock_at < 0) return;
    int m = (int)((s_clock_at + (now - s_clock_tick) / 1000) / 60 % 1440);
    if (m == shown) return;
    shown = m;
    lv_label_set_text_fmt(s_clock, "%d:%02d", (m / 60 + 11) % 12 + 1, m % 60);
}

static void tick(lv_timer_t *t)
{
    uint32_t now = lv_tick_get();
    show_clock(now);
    if (s_hint_at && now - s_hint_at < 0x80000000u) show_hint();
    if (s_asking) {
        uint32_t gone = now - s_ask_at;
        if (gone >= s_ask_ms) {
            answer(UI_CONFIRM_DENY); /* no answer means no */
        } else {
            lv_bar_set_value(s_parc, (int)(1000 - 1000ull * gone / s_ask_ms), LV_ANIM_OFF);
            return; /* the question covers the face */
        }
    }
    if (!pages_at_home()) return; /* a still globe while pages move keeps the swipe smooth */
    static uint32_t due; /* in thirds of a millisecond: 60 a second is 50 thirds apart */
    if ((int32_t)(now * 3 - due) < 0) return;
    due = now * 3 - due > 50 ? now * 3 + 50 : due + 50;
#ifdef ESP_PLATFORM
    /* Straight to the screen, at twice the speed: LVGL would search all its objects for every
     * strip. It still draws the top rows, where labels lie over the globe, and swipes. */
    FACE_LOCK();
    display_send(FACE_X, FACE_Y + FACE_CLEAR, FACE_BOX, FACE_BOX - FACE_CLEAR, FACE_CLEAR, character_row);
    FACE_UNLOCK();
    s_shown = true;
    lv_obj_invalidate_area(s_face, &(lv_area_t){FACE_X, FACE_Y, FACE_X + FACE_BOX - 1, FACE_Y + FACE_CLEAR - 1});
    static uint32_t frames, since; /* a line in the log now and then: how fast the globe really runs */
    if (!frames) since = now;
    if (++frames == 601) {
        ESP_LOGI("ui", "globe: %u frames a second", (unsigned)(600000 / (now - since)));
        lv_mem_monitor_t m;
        lv_mem_monitor(&m);
        ESP_LOGI("ui", "LVGL memory: %u free, biggest %u, peak used %u", (unsigned)m.free_size,
                 (unsigned)m.free_biggest_size, (unsigned)m.max_used);
        frames = 0;
    }
#else
    next_face();
    lv_obj_invalidate(s_face);
#endif
}

/* ---------- widgets ---------- */

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t colour, int width)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(colour), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    if (width) lv_obj_set_width(l, width);
    lv_label_set_text(l, "");
    return l;
}

static lv_obj_t *plain(lv_obj_t *parent, int w, int h, uint32_t colour, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(colour), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, false);
    return o;
}

static void make_mic_icon(lv_obj_t *scr) /* drawn, because LVGL's symbol font has no microphone */
{
    s_mic = plain(scr, 44, 44, 0x1D8BFF, LV_RADIUS_CIRCLE);
    lv_obj_align(s_mic, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_align(plain(s_mic, 10, 18, 0xFFFFFF, 5), LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_t *cup = lv_arc_create(s_mic);
    lv_obj_remove_style(cup, NULL, LV_PART_KNOB);
    lv_obj_remove_style(cup, NULL, LV_PART_INDICATOR);
    lv_obj_set_clickable(cup, false);
    lv_obj_set_size(cup, 20, 20);
    lv_arc_set_bg_angles(cup, 0, 180);
    lv_obj_set_style_arc_width(cup, 2, 0);
    lv_obj_set_style_arc_color(cup, lv_color_white(), 0);
    lv_obj_align(cup, LV_ALIGN_TOP_MID, 0, 11);
    lv_obj_align(plain(s_mic, 2, 5, 0xFFFFFF, 0), LV_ALIGN_TOP_MID, 0, 31);
    lv_obj_set_hidden(s_mic, true);
}

static void on_button(lv_event_t *e)
{
    if (lv_tick_get() - s_ask_at < CONFIRM_ARM_MS) return;
    answer((ui_confirm_t)(intptr_t)lv_event_get_user_data(e));
}

static void make_button(const char *text, uint32_t colour, int x, ui_confirm_t a)
{
    lv_obj_t *b = plain(s_panel, 152, 88, colour, 44);
    lv_obj_set_clickable(b, true);
    lv_obj_align(b, LV_ALIGN_CENTER, x, UI_BTN_DY);
    lv_obj_set_style_bg_opa(b, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_add_event_cb(b, on_button, LV_EVENT_CLICKED, (void *)(intptr_t)a);
    lv_obj_t *l = label(b, &lv_font_montserrat_28, 0xFFFFFF, 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
}

static void make_panel(lv_obj_t *scr)
{
    s_panel = plain(scr, UI_W, UI_H, 0x000000, 0);
    lv_obj_set_clickable(s_panel, true);
    lv_obj_center(s_panel);

    s_parc = lv_bar_create(s_panel); /* time left, a bar along the top */
    lv_obj_set_clickable(s_parc, false);
    lv_obj_set_size(s_parc, UI_W - 64, 6);
    lv_obj_align(s_parc, LV_ALIGN_TOP_MID, 0, 26);
    lv_bar_set_range(s_parc, 0, 1000);
    lv_obj_set_style_radius(s_parc, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(s_parc, 3, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_parc, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_parc, lv_color_hex(0x1C2A3C), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_parc, lv_color_hex(0x3E96FF), LV_PART_INDICATOR);

    s_ptitle = label(s_panel, &lv_font_montserrat_28, 0x7FC4FF, UI_W - 48);
    lv_obj_align(s_ptitle, LV_ALIGN_TOP_MID, 0, 62);
    s_pdetail = label(s_panel, &lv_font_montserrat_20, 0xFFFFFF, UI_W - 40);
    lv_obj_align(s_pdetail, LV_ALIGN_CENTER, 0, -14);

    make_button("No", 0x3A4452, -84, UI_CONFIRM_DENY);
    make_button("Allow", 0x1D7BF0, 84, UI_CONFIRM_ALLOW);
    lv_obj_set_hidden(s_panel, true);
}

void ui_init(void)
{
    bsp_display_lock(UINT32_MAX);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    character_init(lv_tick_get());
    lv_obj_t *home = pages_init(scr);
    character_prepare(FACE_BOX, FACE_BOX, FACE_RAD);
    s_face = plain(home, FACE_BOX, FACE_BOX, 0, 0);
    lv_obj_set_style_bg_opa(s_face, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(s_face, face_event, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_face, face_event, LV_EVENT_COVER_CHECK, NULL);
    lv_obj_set_pos(s_face, FACE_X, FACE_Y);
    lv_obj_set_clickable(s_face, false);

    s_word = label(home, &lv_font_montserrat_28, 0xFFFFFF, 0);
    lv_obj_align(s_word, LV_ALIGN_TOP_MID, 0, 334);
    s_capbox = plain(home, UI_W - 32, 81, 0, 0);
    lv_obj_set_style_bg_opa(s_capbox, LV_OPA_TRANSP, 0);
    s_caption = label(s_capbox, &lv_font_montserrat_24, 0xDCE5EE, UI_W - 32);
    s_clock = label(home, &lv_font_montserrat_20, 0x8A97A6, 0);
    lv_obj_align(s_clock, LV_ALIGN_TOP_LEFT, 34, 18);
    s_wifi = label(home, &lv_font_montserrat_20, 0x8A97A6, 0);
    lv_label_set_text(s_wifi, LV_SYMBOL_WIFI);
    lv_obj_align(s_wifi, LV_ALIGN_TOP_RIGHT, -34, 18);
    s_battery = label(home, &lv_font_montserrat_20, 0x8A97A6, 0);
    make_mic_icon(scr);
    make_panel(scr);

    s_active_at = lv_tick_get();
#ifdef ESP_PLATFORM
    s_go = xSemaphoreCreateBinary();
    s_ready = xSemaphoreCreateBinary();
    FACE_UNLOCK();
    if (xTaskCreatePinnedToCoreWithCaps(face_task, "globe", 4096, NULL, 4, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS)
        ESP_LOGE(TAG, "no memory for the globe's task");
    lv_display_add_event_cb(lv_display_get_default(), on_refreshed, LV_EVENT_REFR_READY, NULL);
#endif
    s_timer = lv_timer_create(tick, TICK_MS, NULL);
    bsp_display_unlock();
    ui_set_state(PUCK_BOOT, NULL);
    ESP_LOGI(TAG, "ui ready");
}

/* ---------- called from the app's tasks ---------- */

static void fade_in(lv_obj_t *o)
{
    lv_obj_fade_in(o, FADE_MS, 0);
}

static void set_y(void *o, int32_t y)
{
    lv_obj_set_y(o, y);
}

/* Shows the caption, and rolls it up at about reading speed if it is longer than its box. */
static void place_caption(void)
{
    bool word = lv_label_get_text(s_word)[0];
    int room = word ? 54 : 81;
    lv_obj_set_height(s_capbox, room);
    lv_obj_align(s_capbox, LV_ALIGN_TOP_MID, 0, word ? CAP_Y : CAP_Y_ALONE);
    lv_anim_delete(s_caption, set_y);
    lv_obj_set_y(s_caption, 0);
    lv_obj_update_layout(s_caption);
    int over = lv_obj_get_height(s_caption) - room;
    if (over <= 0) return;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_caption);
    lv_anim_set_exec_cb(&a, set_y);
    lv_anim_set_values(&a, 0, -over);
    lv_anim_set_delay(&a, 2200);
    lv_anim_set_duration(&a, over * 65);
    lv_anim_start(&a);
}

static void show_hint(void)
{
    s_hint_at = 0;
    lv_label_set_text(s_caption, "Hold to talk");
    lv_obj_set_style_text_color(s_caption, lv_color_hex(0x8A97A6), 0);
    fade_in(s_caption);
    place_caption();
}

void ui_set_state(puck_state_t st, const char *word)
{
    if (st >= PUCK_STATE_COUNT) return;
    bsp_display_lock(UINT32_MAX);
    bool changed = st != s_state, spoke = s_state == PUCK_SPEAKING;
    s_state = st;
    character_set_state(st);
    lv_label_set_text(s_word, word ? word : WORDS[st]);
    if (changed) fade_in(s_word);
    if (changed) {
        s_hint_at = 0;
        lv_obj_set_style_text_color(s_caption, lv_color_hex(0xDCE5EE), 0);
        if (st == PUCK_IDLE && spoke) s_hint_at = (lv_tick_get() + KEEP_REPLY_MS) | 1; /* leave the reply up a while */
        else if (st == PUCK_IDLE) show_hint();
    }
    lv_obj_set_style_text_color(s_wifi, lv_color_hex(st == PUCK_OFFLINE || st == PUCK_BOOT ? 0xFF6B5A : 0x8A97A6), 0);
    place_caption();
    pages_state(st);
    bsp_display_unlock();
    if (changed && st != PUCK_OFFLINE) ui_wake(); /* going offline must not light a dark screen */
}

void ui_set_caption(const char *text)
{
    bsp_display_lock(UINT32_MAX);
    if (strcmp(lv_label_get_text(s_caption), text ? text : "") != 0) {
        lv_label_set_text(s_caption, text ? text : "");
        fade_in(s_caption);
        place_caption();
    }
    bsp_display_unlock();
}

void ui_set_clock(int secs)
{
    bsp_display_lock(UINT32_MAX);
    s_clock_at = secs;
    s_clock_tick = lv_tick_get();
    bsp_display_unlock();
}

void ui_set_battery(int percent, bool charging)
{
    char t[32] = ""; /* no battery fitted: nothing to show */
    const char *sym = percent > 80 ? LV_SYMBOL_BATTERY_FULL : percent > 55 ? LV_SYMBOL_BATTERY_3
                    : percent > 30 ? LV_SYMBOL_BATTERY_2 : percent > 10 ? LV_SYMBOL_BATTERY_1
                    : LV_SYMBOL_BATTERY_EMPTY;
    if (percent >= 0) snprintf(t, sizeof(t), "%s%s %d%%", charging ? LV_SYMBOL_CHARGE " " : "", sym, percent);
    bsp_display_lock(UINT32_MAX);
    if (strcmp(lv_label_get_text(s_battery), t) != 0) {
        lv_label_set_text(s_battery, t);
        lv_obj_set_style_text_color(s_battery, lv_color_hex(percent >= 0 && percent <= 10 && !charging
                                                            ? 0xFF6B5A : 0x8A97A6), 0);
        lv_obj_align_to(s_battery, s_wifi, LV_ALIGN_OUT_LEFT_MID, -10, 0);
    }
    bsp_display_unlock();
}

void ui_set_mic_open(bool open)
{
    bsp_display_lock(UINT32_MAX);
    lv_obj_set_hidden(s_mic, !open);
    bsp_display_unlock();
}

puck_state_t ui_state(void)
{
    return s_state;
}

void ui_confirm_show(const char *title, const char *detail, int timeout_s)
{
    ui_wake();
    bsp_display_lock(UINT32_MAX);
    lv_label_set_text(s_ptitle, title);
    lv_label_set_text(s_pdetail, detail);
    lv_bar_set_value(s_parc, 1000, LV_ANIM_OFF);
    s_ask_at = lv_tick_get();
    s_ask_ms = timeout_s * 1000;
    s_answer = UI_CONFIRM_PENDING;
    s_asking = true;
    lv_obj_set_hidden(s_panel, false);
    bsp_display_unlock();
}

void ui_confirm_hide(void)
{
    bsp_display_lock(UINT32_MAX);
    s_asking = false;
    s_answer = UI_CONFIRM_PENDING;
    lv_obj_set_hidden(s_panel, true);
    bsp_display_unlock();
}

bool ui_confirm_open(void)
{
    return s_asking;
}

ui_confirm_t ui_confirm_result(void)
{
    bsp_display_lock(UINT32_MAX);
    ui_confirm_t a = s_answer;
    s_answer = UI_CONFIRM_PENDING;
    bsp_display_unlock();
    return a;
}

/* ---------- screen power ---------- */

static void set_brightness(int b)
{
    if (b == s_bright) return;
    bsp_display_lock(UINT32_MAX);
    if (s_bright == 0) lv_timer_resume(s_timer);
    if (b == 0) {
        lv_timer_pause(s_timer); /* a dark screen draws nothing */
        pages_home(false);       /* so the touch that lights it lands on nothing */
    }
    s_bright = b;
    bsp_display_brightness_set(b);
    bsp_display_unlock();
}

void ui_set_brightness(int percent)
{
    s_bright_on = percent;
    set_brightness(percent);
}

void ui_wake(void)
{
    s_active_at = lv_tick_get();
    set_brightness(s_bright_on);
}

void ui_power_tick(void)
{
    bsp_display_lock(UINT32_MAX);
    uint32_t quiet = LV_MIN(lv_tick_get() - s_active_at, lv_display_get_inactive_time(NULL));
    bsp_display_unlock();
    bool resting = (s_state == PUCK_IDLE || s_state == PUCK_OFFLINE) && !s_asking;
    if (!resting) s_active_at = lv_tick_get();
    if (!resting || quiet < DIM_AFTER_MS) set_brightness(s_bright_on);
    else set_brightness(quiet < OFF_AFTER_MS ? BRIGHT_DIM : 0);
}
