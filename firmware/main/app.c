/* The puck's normal mode: hold PWR and talk; ChatGPT's answer is spoken back.
 *
 * Tasks: main loop ("net": the network, the conversation, all writing to flash), say (makes the
 * voice), input (buttons and touches, every 10 ms). A turn has a number: pressing a button moves
 * the number on, and whatever still works for an older one stops by itself. */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "app.h"
#include "audio.h"
#include "bringup.h"
#include "buttons.h"
#include "chats.h"
#include "gpt.h"
#include "pmu.h"
#include "protocol.h"
#include "settings.h"
#include "speech.h"
#include "tts.h"
#include "ui.h"
#include "wifi.h"

static const char *TAG = "app";

#define MAX_TALK_MS 60000
#define MIN_TALK_MS 300
#define QUIET_PEAK 250      /* of 32767: a recording that never gets louder holds no speech */
#define LONG_PRESS_MS 1500
#define TEST_WINDOW_MS 5000 /* BOOT this soon after start-up opens the board tests */
#define ERROR_SHOWN_MS 8000

static int16_t *s_rec;                 /* what was said, MAX_TALK_MS at most */
static volatile size_t s_rec_n;
static volatile bool s_talking;
static atomic_uint s_turn;             /* moves on with every press */
static volatile unsigned s_heard;      /* the turn whose recording waits to be answered; 0 = none */
static unsigned s_now;                 /* the turn the main loop works for */
static volatile bool s_ready;          /* on Wi-Fi, signed in, and able to hear */
static volatile bool s_pending_idle;   /* all is sent to the voice; idle once it has been heard */
static volatile uint32_t s_error_at;   /* ms; an error goes away by itself. 0 = none */
static volatile bool s_save_levels;    /* the main loop writes them: it alone may touch flash */
static TaskHandle_t s_net;

typedef struct {
    unsigned turn;
    char text[SENTENCE_MAX];
} line_t;
static QueueHandle_t s_lines;          /* sentences on their way to the voice */
static atomic_int s_unsaid;            /* how many of them are not made yet */

typedef struct {
    uint32_t at;                       /* show it once this much audio has played */
    char text[SENTENCE_MAX];
} said_t;
static QueueHandle_t s_said;           /* captions on their way to the screen */

typedef struct {
    ui_action_kind_t kind;
    uint32_t id;
} order_t;
static QueueHandle_t s_orders;         /* what the main loop should do for the pages */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void mic_cb(const int16_t *pcm, size_t samples, void *ctx)
{
    if (!s_talking || s_rec_n + samples > MAX_TALK_MS / 1000 * PROTO_RATE) return;
    memcpy(s_rec + s_rec_n, pcm, samples * 2);
    s_rec_n += samples;
}

/* Ends whatever is going on: the request, the voice and the captions. */
static void stop_turn(void)
{
    if (atomic_fetch_add(&s_turn, 1) == UINT32_MAX) atomic_fetch_add(&s_turn, 1); /* 0 means none */
    s_heard = 0;
    s_pending_idle = false;
    s_error_at = 0;
    audio_play_flush();
    xQueueReset(s_said);
}

static void show_idle(void)
{
    ui_set_state(PUCK_IDLE, NULL);
    wifi_set_low_latency(false);
}

static void show_error(const char *what)
{
    ui_set_state(PUCK_ERROR, NULL);
    ui_set_caption(what);
    wifi_set_low_latency(false);
    s_error_at = now_ms() | 1;
}

/* ---------- the voice ---------- */

static bool speak(const int16_t *pcm, size_t samples, void *ctx)
{
    unsigned turn = *(unsigned *)ctx;
    const uint8_t *p = (const uint8_t *)pcm;
    size_t left = samples * 2;
    while (left && turn == s_turn) {
        size_t n = audio_play_write(p, left, 100);
        p += n;
        left -= n;
    }
    return turn == s_turn;
}

static void say_task(void *arg)
{
    static line_t line;
    static said_t said;
    bool ok = tts_init();
    ESP_LOGI(TAG, "voice %s", ok ? "ready" : "FAILED");
    for (;;) {
        xQueueReceive(s_lines, &line, portMAX_DELAY);
        if (line.turn == s_turn) {
            said.at = audio_play_queued();
            strcpy(said.text, line.text);
            xQueueSend(s_said, &said, 0);
            if (ui_state() != PUCK_SPEAKING) ui_set_state(PUCK_SPEAKING, NULL);
            uint32_t from = audio_play_queued(), t0 = now_ms();
            if (!tts_say(line.text, g_settings.voice, speak, &line.turn)) ESP_LOGW(TAG, "could not say: %s", line.text);
            ESP_LOGI(TAG, "voice: %lu ms of speech made in %lu ms", (unsigned long)((audio_play_queued() - from) / 32),
                     (unsigned long)(now_ms() - t0));
        }
        if (atomic_fetch_sub(&s_unsaid, 1) == 1)
            ESP_LOGI(TAG, "stack left: voice %u, main loop %u; internal RAM free %u, least %u", (unsigned)uxTaskGetStackHighWaterMark(NULL),
                     (unsigned)uxTaskGetStackHighWaterMark(s_net), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    }
}

static void say(const char *text, unsigned turn)
{
    static line_t line; /* main loop only */
    line.turn = turn;
    snprintf(line.text, sizeof(line.text), "%s", text);
    atomic_fetch_add(&s_unsaid, 1);
    while (xQueueSend(s_lines, &line, pdMS_TO_TICKS(100)) != pdTRUE) {
        if (turn != s_turn) {
            atomic_fetch_sub(&s_unsaid, 1);
            return;
        }
    }
}

/* ---------- the Wi-Fi list ---------- */

/* The font has only plain letters: iPhones put a curly apostrophe in their name. */
static void plain_name(char *out, size_t len, const char *ssid)
{
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)ssid; *p && n + 1 < len;) {
        if (*p < 0x80) {
            out[n++] = *p < 0x20 ? '?' : (char)*p;
            p++;
        } else {
            out[n++] = p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0x98 || p[2] == 0x99) ? '\'' : '?';
            for (p++; (*p & 0xC0) == 0x80; p++) {}
        }
    }
    out[n] = 0;
}

static void on_wifi(const wifi_seen_t *seen, int n, bool scanning)
{
    static ui_net_t *nets;
    if (!nets) nets = heap_caps_calloc(WIFI_SEEN_MAX, sizeof(*nets), MALLOC_CAP_SPIRAM);
    if (!nets) return;
    for (int i = 0; i < n; i++) {
        const wifi_seen_t *s = &seen[i];
        ui_net_t *u = &nets[i];
        strlcpy(u->id, s->ssid, sizeof(u->id));
        plain_name(u->name, sizeof(u->name), s->ssid);
        bool ask = !s->saved && !s->open;
        u->tap = s->unsupported || s->status == WIFI_JOINED || s->status == WIFI_JOINING ? UI_NET_NONE
               : ask || s->status == WIFI_BAD_PASSWORD ? UI_NET_ASK : UI_NET_JOIN;
        u->dot = s->status == WIFI_JOINED ? 0x28C4B8 : s->status == WIFI_NOT_JOINED ? 0x4A5868 : 0xFFB84D;
        const char *signal = s->rssi > -60 ? "Strong" : s->rssi > -72 ? "Good" : "Weak";
        const char *what = s->status == WIFI_JOINED ? "Connected" : s->status == WIFI_JOINING ? "Joining"
                         : s->status == WIFI_BAD_PASSWORD ? "Wrong password. Try again"
                         : s->status == WIFI_FAILED ? "Couldn't join. Try again"
                         : s->unsupported ? "Can't join this type" : NULL;
        if (what) strlcpy(u->sub, what, sizeof(u->sub));
        else snprintf(u->sub, sizeof(u->sub), "%s \u2022 %s", signal, s->saved ? "Saved" : s->open ? "Open" : "Password");
    }
    char raw[33], name[33];
    wifi_name(raw, sizeof(raw));
    plain_name(name, sizeof(name), raw);
    ui_set_networks(nets, n, scanning, name);
}

/* ---------- touches on the pages ---------- */

static void power_off(void)
{
    ESP_LOGI(TAG, "powering off");
    s_ready = false;
    stop_turn();
    for (int i = 0; i < 20 && s_save_levels; i++) vTaskDelay(pdMS_TO_TICKS(100)); /* the net task saves them */
    vTaskDelay(pdMS_TO_TICKS(500)); /* and finishes writing */
    esp_err_t err = pmu_power_off();
    vTaskDelay(pdMS_TO_TICKS(2000));
    ESP_LOGE(TAG, "still on after power off: %s", esp_err_to_name(err));
    ui_power_off_failed();
}

static void order(ui_action_kind_t kind, const char *id)
{
    order_t o = {kind, strtoul(id, NULL, 10)};
    xQueueSend(s_orders, &o, 0);
    xTaskNotifyGive(s_net);
}

static void new_chat(void)
{
    stop_turn();
    order(UI_ACT_NEW_CHAT, "");
    if (s_ready) show_idle();
    ui_set_caption("New conversation");
}

static void on_action(const ui_action_t *a)
{
    switch (a->kind) {
    case UI_ACT_VOLUME:
        g_volume = a->value;
        audio_set_volume(g_volume);
        audio_beep(660, 80); /* hear the new level */
        s_save_levels = true;
        break;
    case UI_ACT_BRIGHTNESS:
        g_brightness = a->value;
        s_save_levels = true;
        break;
    case UI_ACT_WIFI_SCAN: wifi_scan(); break;
    case UI_ACT_WIFI_JOIN: wifi_join(a->id, a->value ? a->text : NULL); break;
    case UI_ACT_POWER_OFF: power_off(); break;
    case UI_ACT_LIST_CHATS: order(a->kind, ""); break;
    case UI_ACT_NEW_CHAT: new_chat(); break;
    case UI_ACT_OPEN_CHAT:
        stop_turn();
        order(a->kind, a->id);
        if (s_ready) show_idle();
        ui_set_caption("Carrying on from there");
        break;
    case UI_ACT_VOICE:
        strlcpy(g_settings.voice, a->id, sizeof(g_settings.voice));
        ui_set_voice(g_settings.voice);
        s_save_levels = true;
        order(a->kind, "");
        break;
    default: break;
    }
}

/* ---------- buttons ---------- */

static void talk_press(void)
{
    ui_wake();
    if (!s_ready) { /* the screen already says why */
        audio_beep(220, 120);
        return;
    }
    stop_turn(); /* barge-in */
    wifi_set_low_latency(true);
    pmu_set_key_shutdown(false); /* a long talk must not power the puck off */
    s_rec_n = 0;
    s_talking = true;
    ui_set_mic_open(true);
    ui_set_state(PUCK_LISTENING, NULL);
    ui_set_caption("");
}

static void talk_release(void)
{
    if (!s_talking) return;
    vTaskDelay(pdMS_TO_TICKS(60)); /* the last word is still on its way from the microphone */
    s_talking = false;
    ui_set_mic_open(false);
    pmu_set_key_shutdown(true);
    size_t n = s_rec_n;
    int peak = 0;
    for (size_t i = PROTO_RATE / 10; i < n; i++) /* not the button's own click */
        if (abs(s_rec[i]) > peak) peak = abs(s_rec[i]);
    ESP_LOGI(TAG, "heard %u ms, peak %d", (unsigned)(n / 16), peak);
    if (n < MIN_TALK_MS * 16 || peak < QUIET_PEAK) {
        show_idle();
        ui_set_caption("Hold the bottom button while you talk");
        return;
    }
    ui_set_state(PUCK_THINKING, NULL);
    s_heard = s_turn;
    xTaskNotifyGive(s_net);
}

#if CONFIG_GADGET_TEST
static volatile int s_test_ms;
void app_test_talk(int ms) { s_test_ms = ms; }
void app_test_say(const char *text) /* the voice alone, without a network */
{
    speech_reset();
    speech_feed(text);
    static char one[SENTENCE_MAX];
    while (speech_next(one, sizeof(one), true)) say(one, s_turn);
}
#endif

static void input_task(void *arg)
{
    TickType_t talk_since = 0, aux_since = 0;
    bool aux_long_done = false;
    TickType_t last_status = 0, last_power = 0;
    for (;;) {
        TickType_t now = xTaskGetTickCount();
#if CONFIG_GADGET_TEST
        static TickType_t test_until;
        if (s_test_ms) {
            talk_since = now;
            test_until = now + pdMS_TO_TICKS(s_test_ms);
            s_test_ms = 0;
            talk_press();
        } else if (test_until && now > test_until) {
            test_until = 0;
            talk_release();
        }
#endif
        switch (buttons_poll(BTN_TALK)) {
        case BTN_PRESSED:
            talk_since = now;
            talk_press();
            break;
        case BTN_RELEASED:
            talk_release();
            break;
        default:
            if (s_talking && now - talk_since > pdMS_TO_TICKS(MAX_TALK_MS)) talk_release();
        }

        /* BOOT: short press stops speaking; hold 1.5 s for a new conversation. */
        switch (buttons_poll(BTN_AUX)) {
        case BTN_PRESSED:
            if (now < pdMS_TO_TICKS(TEST_WINDOW_MS)) bringup_restart();
            aux_since = now;
            ui_wake();
            aux_long_done = false;
            break;
        case BTN_RELEASED:
            if (!aux_long_done && !s_talking) {
                stop_turn();
                if (s_ready) show_idle();
            }
            break;
        default:
            if (buttons_held(BTN_AUX) && !aux_long_done && !s_talking && now - aux_since > pdMS_TO_TICKS(LONG_PRESS_MS)) {
                aux_long_done = true;
                new_chat();
                audio_beep(660, 80);
                audio_beep(880, 80);
            }
        }

        ui_action_t touched;
        while (ui_next_action(&touched)) on_action(&touched);

        static said_t said; /* captions keep step with the voice, not with the network */
        if (xQueuePeek(s_said, &said, 0) == pdTRUE && (int32_t)(audio_play_played() - said.at) >= 0) {
            xQueueReceive(s_said, &said, 0);
            ui_set_caption(said.text);
        }

        if (s_pending_idle && !s_unsaid && !audio_play_busy()) {
            s_pending_idle = false;
            show_idle();
        }
        if (s_error_at && now_ms() - s_error_at > ERROR_SHOWN_MS) {
            s_error_at = 0;
            if (s_ready) show_idle();
        }

        if (now - last_power > pdMS_TO_TICKS(1000)) {
            last_power = now;
            ui_power_tick();
        }
        if (!last_status || now - last_status > pdMS_TO_TICKS(5000)) {
            last_status = now;
            ui_set_battery(pmu_battery_percent(), pmu_charging());
            static int n;
            if (n++ % 60 == 10) pmu_log(); /* 50 s after start, then every 5 minutes */
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* ---------- a turn ---------- */

static bool go(void) { return s_now == s_turn; }

static char *s_reply; /* the whole answer, as text, for the conversation */
#define REPLY_MAX 8192

static void on_reply(const char *delta)
{
    static char one[SENTENCE_MAX];
    strlcat(s_reply, delta, REPLY_MAX);
    speech_feed(delta);
    while (go() && speech_next(one, sizeof(one), false)) say(one, s_now);
}

static void on_search(void)
{
    if (!go()) return;
    ui_set_state(PUCK_ACTING, NULL);
    ui_set_caption("Searching the web");
}

static void sign_in_ended(void)
{
    settings_set("refresh", ""); /* it is of no more use; the ID stays, for signing in again */
}

static void answer_turn(void)
{
    static char said[1200], shown[200];
    uint32_t t0 = now_ms();
    s_now = s_heard;
    s_heard = 0;
    gpt_result_t r = gpt_transcribe(s_rec, s_rec_n, go, said, sizeof(said));
    if (!go()) return;
    if (r != GPT_OK) {
        show_error(g_gpt_error);
        return;
    }
    uint32_t t1 = now_ms();
    char *p = said + strspn(said, " \n");
    if (!p[0]) {
        show_idle();
        ui_set_caption("I didn't catch that");
        return;
    }
    speech_reset(); /* the same cleaning gives the font only what it has */
    speech_feed(p);
    char one[SENTENCE_MAX];
    snprintf(shown, sizeof(shown), "\"");
    while (speech_next(one, sizeof(one), true)) {
        if (shown[1]) strlcat(shown, " ", sizeof(shown) - 1);
        strlcat(shown, one, sizeof(shown) - 1);
    }
    strlcat(shown, "\"", sizeof(shown));
    ui_set_caption(shown);

    speech_reset();
    s_reply[0] = 0;
    r = gpt_ask(chats_history(), p, go, on_reply, on_search);
    while (go() && r == GPT_OK && speech_next(one, sizeof(one), true)) say(one, s_now);
    ESP_LOGI(TAG, "turn: %lu ms to hear it, %lu ms to answer", (unsigned long)(t1 - t0), (unsigned long)(now_ms() - t1));
    if (s_reply[0]) chats_add(p, s_reply); /* also when stopped partway: it was partly heard */
    if (!go()) return;
    if (r == GPT_SIGN_IN) sign_in_ended();
    else if (r != GPT_OK) show_error(g_gpt_error);
    else s_pending_idle = true;
}

/* ---------- the main loop ---------- */

/* Never fail silently: the offline screen always says what is missing. */
static void not_ready(puck_state_t st, const char *why)
{
    static const char *shown;
    if (ui_state() == st && shown == why) return;
    shown = why;
    s_error_at = 0; /* this one stays */
    ui_set_state(st, NULL);
    ui_set_caption(why);
}

static void save_settings(void)
{
    wifi_save_if_needed();
    if (!s_save_levels) return;
    s_save_levels = false;
    settings_save_levels();
}

static void do_orders(void)
{
    static ui_item_t *items;
    order_t o;
    while (xQueueReceive(s_orders, &o, 0) == pdTRUE) {
        if (o.kind == UI_ACT_NEW_CHAT) {
            chats_new();
        } else if (o.kind == UI_ACT_OPEN_CHAT) {
            if (!chats_open(o.id)) ui_set_caption("That one is gone");
        } else if (o.kind == UI_ACT_LIST_CHATS) {
            if (!items) items = heap_caps_calloc(UI_ITEMS, sizeof(*items), MALLOC_CAP_SPIRAM);
            if (items) ui_set_chats(items, chats_list(items));
        } else if (o.kind == UI_ACT_VOICE && !s_talking && !s_heard && !s_unsaid) {
            say("This is how I sound.", s_turn);
            s_pending_idle = true;
        }
    }
}

static void keep_clock(void)
{
    static bool asked;
    static uint32_t shown_at;
    if (!asked) {
        esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        asked = esp_netif_sntp_init(&cfg) == ESP_OK;
    }
    time_t t = time(NULL);
    if (t < 1700000000 || (shown_at && now_ms() - shown_at < 600000)) return;
    shown_at = now_ms() | 1;
    struct tm tm;
    localtime_r(&t, &tm);
    ui_set_clock(tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec);
}

/* Says what is missing, or that the puck can be talked to. */
static bool check_ready(void)
{
    static uint32_t retry_at;
    if (!wifi_up()) {
        not_ready(PUCK_OFFLINE, g_nnets ? "Looking for Wi-Fi.\nSwipe down to pick one" : "No Wi-Fi yet.\nSwipe down to add one");
        return false;
    }
    keep_clock();
    if (!g_settings.refresh[0] || !g_settings.client_id[0] || !g_settings.model[0]) {
        not_ready(PUCK_ERROR, "Not signed in to ChatGPT.\nPlug me into a computer");
        return false;
    }
    if (!g_settings.stt_key[0]) {
        not_ready(PUCK_ERROR, "Speech key missing.\nPlug me into a computer");
        return false;
    }
    if (gpt_ready()) return true;
    if (retry_at && (int32_t)(now_ms() - retry_at) < 0) return false;
    if (!s_ready && !retry_at) not_ready(PUCK_OFFLINE, "Signing in to ChatGPT");
    gpt_result_t r = gpt_renew();
    retry_at = r == GPT_OK ? 0 : (now_ms() + 15000) | 1;
    if (r == GPT_SIGN_IN) sign_in_ended();
    else if (r != GPT_OK) not_ready(PUCK_OFFLINE, g_gpt_error);
    return r == GPT_OK;
}

static void net_task(void *arg)
{
    chats_init();
    for (;;) {
        save_settings();
        do_orders();
        if (!s_heard) { /* never between a question and its answer */
            bool ready = check_ready();
            if (ready && !s_ready) {
                ui_set_state(PUCK_IDLE, NULL);
                ui_set_caption("");
            }
            s_ready = ready;
        }
        if (s_heard) answer_turn();
        else ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
    }
}

static void start_task(TaskFunction_t fn, const char *name, uint32_t stack, int prio, int core, uint32_t caps, TaskHandle_t *handle)
{
    bool ok = xTaskCreatePinnedToCoreWithCaps(fn, name, stack, NULL, prio, handle, core, caps) == pdPASS;
    ESP_LOGI(TAG, "task %s %s; internal RAM free %u, largest block %u", name, ok ? "started" : "FAILED",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!ok) ui_set_caption("Out of memory. Please restart me");
}

static void *psram(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }

void app_run(void)
{
    cJSON_Hooks hooks = {.malloc_fn = psram, .free_fn = free};
    cJSON_InitHooks(&hooks);
    esp_log_level_set("HTTP_CLIENT", ESP_LOG_ERROR); /* waiting for an answer is not a warning */
    setenv("TZ", g_settings.tz, 1);
    tzset();
    atomic_store(&s_turn, 1);
    s_said = xQueueCreateWithCaps(64, sizeof(said_t), MALLOC_CAP_SPIRAM);
    s_lines = xQueueCreateWithCaps(32, sizeof(line_t), MALLOC_CAP_SPIRAM);
    s_orders = xQueueCreate(8, sizeof(order_t));
    s_rec = heap_caps_malloc(MAX_TALK_MS / 1000 * PROTO_RATE * 2, MALLOC_CAP_SPIRAM);
    s_reply = heap_caps_calloc(1, REPLY_MAX, MALLOC_CAP_SPIRAM);
    if (!s_said || !s_lines || !s_orders || !s_rec || !s_reply) {
        ui_set_state(PUCK_OFFLINE, "Out of memory");
        return;
    }
    audio_set_volume(g_volume);
    ui_set_levels(g_volume, g_brightness);
    for (int i = 0; i < TTS_VOICES; i++) ui_add_voice(TTS_VOICE_NAMES[i], i == 0);
    if (!g_settings.voice[0]) strcpy(g_settings.voice, TTS_VOICE_NAMES[0]);
    ui_set_voice(g_settings.voice);
    ui_set_state(PUCK_OFFLINE, "Connecting");
    if (wifi_start(on_wifi) != ESP_OK) ESP_LOGE(TAG, "Wi-Fi did not start");
    audio_mic_set_cb(mic_cb, NULL);
    start_task(net_task, "net", 10240, 6, 0, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, &s_net);
    start_task(say_task, "say", 6144, 4, 1, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, NULL);
    start_task(input_task, "input", 4096, 8, 1, MALLOC_CAP_SPIRAM, NULL);
}
