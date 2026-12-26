/* Runs the puck's real ui.c + character.c on the Mac.
 *   ui_sim <scene> <seconds>   raw RGB565 frames on stdout, 368x448, 30 a second
 *   ui_sim check               touch, timeout and screen-power tests */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "audio.h"
#include "ui.h"
#include "pages.h"

#define CX (UI_W / 2)
#define BY (UI_H / 2 + UI_BTN_DY)
static uint16_t s_fb[UI_W * UI_H];
static uint32_t s_now;
static int s_bright = 80, s_mic, s_play;
static bool s_down;
static int s_px, s_py;

int bsp_display_brightness_set(int p) { s_bright = p; return 0; }
int audio_mic_level(void) { return s_mic; }
int audio_play_level(void) { return s_play; }
static uint32_t now_cb(void) { return s_now; }
static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px) { (void)a; (void)px; lv_display_flush_ready(d); }
static void touch(lv_indev_t *i, lv_indev_data_t *d)
{
    (void)i;
    d->point.x = s_px;
    d->point.y = s_py;
    d->state = s_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void run_ms(int ms)
{
    for (int t = 0; t < ms; t += 11) {
        s_now += 11;
        float s = s_now / 1000.0f; /* speech-like loudness */
        float e = fabsf(sinf(s * 9) * sinf(s * 2.3f + 1)) * (sinf(s * 1.1f) > -0.6f);
        s_mic = (int)(e * 11000);
        s_play = (int)(e * 15000);
        lv_timer_handler();
    }
}

static void tap(int x, int y)
{
    s_px = x; s_py = y;
    s_down = true; run_ms(120);
    s_down = false; run_ms(120);
}

static int s_bad;
static void expect(const char *what, bool ok) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); s_bad += !ok; }

static void swipe(int x0, int y0, int x1, int y1)
{
    s_px = x0; s_py = y0;
    s_down = true; run_ms(30);
    for (int i = 1; i <= 8; i++) { s_px = x0 + (x1 - x0) * i / 8; s_py = y0 + (y1 - y0) * i / 8; run_ms(16); }
    s_down = false; run_ms(900);
}

static const ui_item_t CHATS[] = {
    {"22222222-0000-0000-0000-000000000001", "What's the weather doing in Sydney today?", "4 min ago", true},
    {"22222222-0000-0000-0000-000000000002", "How long do I roast a chicken for?", "3 h ago", false},
};

static bool next_is(ui_action_kind_t k, const char *id)
{
    ui_action_t a;
    bool any = ui_next_action(&a);
    if (any && a.kind == k && strcmp(a.id, id) == 0) return true;
    if (getenv("WHY")) printf("      got %d kind %d id %s\n", any, any ? a.kind : -1, any ? a.id : "");
    return false;
}

static const ui_net_t NETS[] = {
    {"HomeNet", "HomeNet", "Connected", UI_NET_NONE, 0x28C4B8},
    {"Cafe Guest", "Cafe Guest", "Good \u2022 Open", UI_NET_JOIN, 0x4A5868},
    {"Sam\u2019s iPhone 17", "Sam's iPhone 17", "Strong \u2022 Password", UI_NET_ASK, 0x4A5868},
    {"WiFi-13D17C", "WiFi-13D17C", "Weak \u2022 Password", UI_NET_ASK, 0x4A5868},
};

/* the middle of a key: column of six, row of five */
static void key(int col, int row) { tap(4 + 60 * col + 30, 126 + 60 * row + 28); }

static void drain(void) { ui_action_t a; while (ui_next_action(&a)) {} }

static void check_wifi(void)
{
    ui_action_t a;
    drain();
    ui_set_networks(NETS, 4, false, "HomeNet");
    tap(CX, 294);
    expect("the Wi-Fi row looks for networks", next_is(UI_ACT_WIFI_SCAN, ""));
    ui_set_networks(NETS, 4, false, "HomeNet");
    run_ms(100);
    tap(CX, 105);
    expect("the network in use does nothing when tapped", !ui_next_action(&a));
    tap(CX, 195);
    expect("an open network is joined at once", ui_next_action(&a) && a.kind == UI_ACT_WIFI_JOIN && !strcmp(a.id, "Cafe Guest") && !a.value);
    tap(CX, 290);
    key(0, 0);
    ui_set_networks(NETS, 1, false, ""); /* a scan landing now must not disturb the keyboard */
    tap(310, 92);
    expect("Join waits for eight letters", !ui_next_action(&a));
    key(3, 4); key(1, 0);              /* one capital: B, */
    key(2, 0);                         /* then c */
    key(4, 4); key(0, 0); key(1, 0);   /* 12 */
    key(3, 4); key(2, 1); key(4, 0);   /* marks: ' < */
    key(5, 0); key(5, 4);              /* one more, and take it back */
    tap(CX, 126 + 60 * 3 + 28);        /* space */
    tap(CX, 126 + 60 * 4 + 28);        /* abc */
    key(3, 4); key(3, 4); key(0, 0); key(1, 0); /* caps lock: AB */
    tap(310, 92);
    bool got = ui_next_action(&a);
    if (getenv("WHY")) printf("      typed [%s] for [%s]\n", a.text, a.id);
    expect("a typed password goes with the network's exact name", got && a.kind == UI_ACT_WIFI_JOIN && a.value == 1 &&
           !strcmp(a.id, "Sam\u2019s iPhone 17") && !strcmp(a.text, "aBc12'< AB"));
    ui_set_networks(NETS, 4, false, "HomeNet");
    run_ms(100);
    tap(CX, 290);
    tap(40, 34);
    tap(CX, 195);
    expect("Back leaves the keyboard for the list", ui_next_action(&a) && !strcmp(a.id, "Cafe Guest"));
    tap(40, 34);
    tap(CX, 294);
    expect("and Back again leaves it for settings", next_is(UI_ACT_WIFI_SCAN, ""));
    ui_net_t many[12];
    for (int i = 0; i < 12; i++) many[i] = NETS[i % 4];
    ui_set_networks(many, 12, false, "HomeNet");
    run_ms(100);
    tap(40, 34);
    drain();
}

static void check_pages(void)
{
    drain();
    ui_set_levels(75, 80);
    ui_add_voice("Normal", true); ui_add_voice("Deep", false); ui_set_voice("Normal");
    swipe(320, 220, 40, 220);
    expect("there is nothing to the right of the globe", pages_at_home());
    swipe(40, 220, 320, 220);
    drain();
    ui_set_state(PUCK_LISTENING, NULL);
    run_ms(900);
    ui_set_state(PUCK_IDLE, NULL);
    drain();
    swipe(40, 220, 320, 220);
    expect("talking went back to the globe; swipe right asks for conversations", next_is(UI_ACT_LIST_CHATS, ""));
    ui_set_chats(CHATS, 2);
    run_ms(100);
    tap(CX, 320);
    expect("a tap picks that conversation", next_is(UI_ACT_OPEN_CHAT, CHATS[1].id));
    run_ms(900);
    swipe(CX, 60, CX, 400);
    drain();
    tap(CX, 370);
    expect("swipe down opens settings; the voice button asks for the next voice", next_is(UI_ACT_VOICE, "Deep"));
    swipe(290, 216, 120, 216);
    ui_action_t a;
    expect("dragging the brightness bar changes it", ui_next_action(&a) && a.kind == UI_ACT_BRIGHTNESS && a.value < 60 && s_bright == a.value);
    check_wifi();
    drain();
    tap(328, 34);
    expect("the power button only asks", !ui_next_action(&a));
    tap(CX, 358);
    expect("Cancel powers nothing off", !ui_next_action(&a));
    tap(CX, 370);
    expect("and goes back to settings", next_is(UI_ACT_VOICE, "Deep"));
    drain();
    tap(328, 34);
    tap(CX, 278);
    expect("Power off on the second page does it", next_is(UI_ACT_POWER_OFF, ""));
    tap(CX, 278);
    expect("and only once", !ui_next_action(&a));
    ui_power_off_failed();
    tap(CX, 358);
    swipe(CX, 430, CX, 60);
    drain();
    tap(CX, 370);
    expect("swipe up closes settings", !next_is(UI_ACT_VOICE, "Deep"));
    ui_set_levels(75, 80);
    lv_mem_monitor_t m;
    ui_item_t many[UI_ITEMS];
    for (int i = 0; i < UI_ITEMS; i++) many[i] = CHATS[i % 2];
    ui_set_chats(many, UI_ITEMS);
    run_ms(200);
    lv_mem_monitor(&m);
    printf("      LVGL memory in use with both lists full: %u bytes\n", (unsigned)(m.total_size - m.free_size));
}

static int check(void)
{
    ui_set_state(PUCK_ACTING, NULL);
    ui_confirm_show("Add a note?", "Test", 5);
    tap(CX + 84, BY);
    expect("a tap in the first 0.7 s is ignored", ui_confirm_open());
    run_ms(800);
    tap(CX + 84, BY);
    expect("Allow button says allow", !ui_confirm_open() && ui_confirm_result() == UI_CONFIRM_ALLOW);
    expect("the answer is read once", ui_confirm_result() == UI_CONFIRM_PENDING);
    ui_confirm_show("Add a note?", "Test", 5);
    run_ms(800);
    tap(CX, 150);
    expect("a tap on the text does nothing", ui_confirm_open());
    tap(CX - 84, BY);
    expect("No button says no", ui_confirm_result() == UI_CONFIRM_DENY);
    ui_confirm_show("Add a note?", "Test", 5);
    run_ms(5200);
    expect("no answer in time means no", ui_confirm_result() == UI_CONFIRM_DENY && !ui_confirm_open());
    ui_confirm_show("Add a note?", "Test", 5);
    ui_confirm_hide();
    run_ms(5200);
    expect("a withdrawn question gives no answer", ui_confirm_result() == UI_CONFIRM_PENDING);

    ui_set_state(PUCK_IDLE, NULL);
    ui_wake();
    for (int i = 0; i < 25; i++) { run_ms(1000); ui_power_tick(); }
    expect("bright for the first 25 s", s_bright == 80);
    for (int i = 0; i < 10; i++) { run_ms(1000); ui_power_tick(); }
    expect("dim after 30 s idle", s_bright == 15);
    for (int i = 0; i < 95; i++) { run_ms(1000); ui_power_tick(); }
    expect("off after 2 min idle", s_bright == 0);
    ui_set_state(PUCK_OFFLINE, NULL);
    expect("losing the link does not light a dark screen", s_bright == 0);
    ui_set_state(PUCK_LISTENING, NULL);
    expect("talking lights it", s_bright == 80);
    for (int i = 0; i < 200; i++) { run_ms(1000); ui_power_tick(); }
    expect("stays lit while busy", s_bright == 80);
    ui_set_state(PUCK_IDLE, NULL);
    for (int i = 0; i < 130; i++) { run_ms(1000); ui_power_tick(); }
    expect("off again", s_bright == 0);
    tap(CX, UI_H / 2);
    ui_power_tick();
    expect("a touch lights it", s_bright == 80);
    check_pages();
    return s_bad != 0;
}

int main(int argc, char **argv)
{
    lv_init();
    lv_tick_set_cb(now_cb);
    lv_display_t *d = lv_display_create(UI_W, UI_H);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d, s_fb, NULL, sizeof(s_fb), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d, flush);
    lv_indev_t *in = lv_indev_create();
    lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in, touch);
    ui_init();
    if (argc > 1 && !strcmp(argv[1], "check")) return check();
    if (argc < 3) { fprintf(stderr, "usage: ui_sim scene seconds | ui_sim check\n"); return 2; }

    const char *sc = argv[1];
    ui_set_battery(-1, true);
    ui_set_clock(20 * 3600 + 42 * 60);
    ui_set_levels(75, 80);
    ui_add_voice("Normal", true); ui_add_voice("Deep", false); ui_set_voice("Normal");
    static const struct { const char *name; puck_state_t st; const char *cap; } S[] = {
        {"boot", PUCK_BOOT, ""},
        {"offline", PUCK_OFFLINE, "Looking for Wi-Fi.\nSwipe down to pick one"},
        {"idle", PUCK_IDLE, ""},
        {"listening", PUCK_LISTENING, ""},
        {"thinking", PUCK_THINKING, "\"What's the weather doing in Sydney today?\""},
        {"speaking", PUCK_SPEAKING, "It's 26 degrees and sunny, with a storm likely after five."},
        {"acting", PUCK_ACTING, "Searching the web"},
        {"error", PUCK_ERROR, "ChatGPT limit reached.\nTry again later"},
        {"confirm", PUCK_ACTING, ""},
        {"chats", PUCK_IDLE, NULL}, {"settings", PUCK_IDLE, NULL}, {"wifi", PUCK_IDLE, NULL}, {"password", PUCK_IDLE, NULL}, {"power", PUCK_IDLE, NULL},
    };
    int k = -1;
    for (unsigned i = 0; i < sizeof(S) / sizeof(S[0]); i++) if (!strcmp(sc, S[i].name)) k = i;
    if (k < 0) { fprintf(stderr, "unknown scene %s\n", sc); return 2; }
    bool boot = !strcmp(sc, "boot");
    if (!boot) run_ms(1500);
    ui_set_state(S[k].st, NULL);
    if (S[k].cap && S[k].st != PUCK_IDLE) ui_set_caption(S[k].cap);
    ui_set_mic_open(S[k].st == PUCK_LISTENING);
    if (!boot) run_ms(1200);
    if (!strcmp(sc, "confirm"))
        ui_confirm_show("Add a reminder?", "Call the dentist about moving Thursday's appointment\n\nTue 22 Dec, 9:00 am", 30);
    if (!strcmp(sc, "chats")) { swipe(40, 220, 320, 220); ui_set_chats(CHATS, 2); }
    if (!strcmp(sc, "settings") || !strcmp(sc, "power") || !strcmp(sc, "wifi") || !strcmp(sc, "password")) {
        ui_set_networks(NETS, 4, false, "HomeNet");
        swipe(CX, 60, CX, 400);
        if (!strcmp(sc, "power")) tap(328, 34);
        else if (strcmp(sc, "settings")) { tap(CX, 294); ui_set_networks(NETS, 4, false, "HomeNet"); run_ms(100); }
        if (!strcmp(sc, "password")) { tap(CX, 290); key(3, 4); key(1, 1); key(0, 0); key(4, 2); key(2, 3); }
    }
    for (int n = (int)(atof(argv[2]) * 30); n > 0; n--) {
        run_ms(33);
        fwrite(s_fb, 1, sizeof(s_fb), stdout);
    }
    return 0;
}
