/* The puck's conversations, and settings. */
#include <stdio.h>
#include <string.h>
#include "bsp/esp-bsp.h"
#include "lvgl.h"
#include "pages.h"
#include "ui.h"

#define TEXT 0xE6EDF5
#define SOFT 0x8A97A6
#define TEAL 0x28C4B8
#define AMBER 0xFFB84D
#define CARD 0x111B26
#define CARD_ON 0x1D2E40
#define CARD_W (UI_W - 32)
#define ACTIONS 8
#define UI_NETS 12

static lv_obj_t *s_tv, *s_home, *s_chats, *s_quick;
static lv_obj_t *s_chat_list, *s_dots[2];
static lv_obj_t *s_vol, *s_bri, *s_voice;
static lv_obj_t *s_off, *s_off_title, *s_off_note, *s_off_yes, *s_off_no;
static ui_item_t s_items[UI_ITEMS];
static char s_voices[UI_VOICES][16];
static int s_nvoices, s_voice_i;
static lv_obj_t *s_net, *s_net_page, *s_net_title, *s_net_list, *s_rescan, *s_pass_box, *s_pass, *s_keys, *s_join;
static char s_net_id[UI_NETS][33], s_net_name[UI_NETS][33];
static uint8_t s_net_tap[UI_NETS];
static char s_pass_id[33], s_typed[64];

/* ---------- what was touched, for the app's task to act on ---------- */

static ui_action_t s_q[ACTIONS];
static unsigned s_qh, s_qt;

static void act_text(ui_action_kind_t kind, const char *id, int value, const char *body)
{
    if (s_qh - s_qt >= ACTIONS) return;
    ui_action_t *a = &s_q[s_qh % ACTIONS];
    a->kind = kind;
    a->value = value;
    snprintf(a->id, sizeof(a->id), "%s", id ? id : "");
    snprintf(a->text, sizeof(a->text), "%s", body);
    s_qh++;
}

static void act(ui_action_kind_t kind, const char *id, int value)
{
    act_text(kind, id, value, "");
}

bool ui_next_action(ui_action_t *out)
{
    if (s_qh == s_qt) return false; /* checked every 10 ms: do not wait for the display each time */
    bsp_display_lock(UINT32_MAX);
    *out = s_q[s_qt % ACTIONS];
    memset(&s_q[s_qt % ACTIONS], 0, sizeof(s_q[0])); /* it may hold a password */
    s_qt++;
    bsp_display_unlock();
    return true;
}

/* ---------- building blocks ---------- */

static lv_obj_t *box(lv_obj_t *parent, int w, int h, uint32_t colour, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(colour), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(o, false);
    return o;
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *font, uint32_t colour, const char *s)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(colour), 0);
    lv_label_set_text(l, s);
    return l;
}

static lv_obj_t *button(lv_obj_t *parent, const char *s, uint32_t colour, int w, lv_event_cb_t cb, lv_obj_t **label)
{
    lv_obj_t *b = box(parent, w, 64, colour, 32);
    lv_obj_set_style_bg_opa(b, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = text(b, &lv_font_montserrat_24, 0xFFFFFF, s);
    lv_obj_center(l);
    if (label) *label = l;
    return b;
}

static lv_obj_t *list_page(lv_obj_t *tile, const char *title)
{
    lv_obj_align(text(tile, &lv_font_montserrat_28, TEXT, title), LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_t *c = lv_obj_create(tile);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, UI_W, UI_H - 66 - 30); /* stops above the page dots */
    lv_obj_set_pos(c, 0, 66);
    lv_obj_set_scroll_dir(c, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(c, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(c, 10, 0);
    lv_obj_set_style_pad_bottom(c, 20, 0);
    return c;
}

static void list_note(lv_obj_t *list, const char *s)
{
    lv_obj_clean(list);
    lv_obj_t *l = text(list, &lv_font_montserrat_24, SOFT, s);
    lv_obj_set_width(l, UI_W - 60);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(l, 110, 0);
}

static lv_obj_t *card(lv_obj_t *list, const char *name, const char *sub, uint32_t dot, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *b = box(list, CARD_W, LV_SIZE_CONTENT, CARD, 22);
    lv_obj_set_style_pad_hor(b, 18, 0);
    lv_obj_set_style_pad_ver(b, 14, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(CARD_ON), LV_STATE_PRESSED);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, arg);
    lv_obj_t *n = text(b, &lv_font_montserrat_24, TEXT, name);
    lv_label_set_long_mode(n, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(n, CARD_W - 36);
    lv_obj_set_style_max_height(n, 2 * lv_font_get_line_height(&lv_font_montserrat_24), 0);
    if (sub) {
        lv_obj_t *d = box(b, 12, 12, dot, 6);
        lv_obj_set_clickable(d, false);
        lv_obj_align_to(d, n, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 13);
        lv_obj_t *l = text(b, &lv_font_montserrat_20, SOFT, sub);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_size(l, CARD_W - 58, lv_font_get_line_height(&lv_font_montserrat_20));
        lv_obj_align_to(l, n, LV_ALIGN_OUT_BOTTOM_LEFT, 22, 7);
    }
    return b;
}

/* ---------- the puck's own conversations ---------- */

static void on_chat(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0) act(UI_ACT_NEW_CHAT, NULL, 0);
    else act(UI_ACT_OPEN_CHAT, s_items[i].id, 0);
    pages_home(true);
}

void ui_set_chats(const ui_item_t *items, int n)
{
    bsp_display_lock(UINT32_MAX);
    if (n > UI_ITEMS) n = UI_ITEMS;
    memcpy(s_items, items, n * sizeof(*items));
    lv_obj_clean(s_chat_list);
    lv_obj_t *b = button(s_chat_list, LV_SYMBOL_PLUS "  New conversation", 0x12857D, CARD_W, NULL, NULL);
    lv_obj_add_event_cb(b, on_chat, LV_EVENT_CLICKED, (void *)(intptr_t)-1);
    for (int i = 0; i < n; i++)
        card(s_chat_list, s_items[i].name, s_items[i].sub, s_items[i].on ? TEAL : 0x4A5868, on_chat,
             (void *)(intptr_t)i);
    lv_obj_scroll_to_y(s_chat_list, 0, LV_ANIM_OFF);
    bsp_display_unlock();
}

/* ---------- settings ---------- */

static void on_slider(lv_event_t *e)
{
    lv_obj_t *s = lv_event_get_target(e);
    int v = lv_slider_get_value(s);
    bool done = lv_event_get_code(e) == LV_EVENT_RELEASED;
    if (s == s_bri) {
        ui_set_brightness(v);
        if (done) act(UI_ACT_BRIGHTNESS, NULL, v);
    } else if (done) {
        act(UI_ACT_VOLUME, NULL, v);
    }
}

static lv_obj_t *slider(const char *name, int y, int min)
{
    lv_obj_set_pos(text(s_quick, &lv_font_montserrat_24, TEXT, name), 32, y);
    lv_obj_t *s = lv_slider_create(s_quick);
    lv_obj_remove_style_all(s);
    lv_obj_set_size(s, UI_W - 56, 48);
    lv_obj_set_pos(s, 28, y + 36);
    lv_slider_set_range(s, min, 100);
    lv_obj_set_style_radius(s, 24, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s, lv_color_hex(CARD_ON), LV_PART_MAIN);
    lv_obj_set_style_clip_corner(s, true, LV_PART_MAIN);
    lv_obj_set_style_radius(s, 24, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, lv_color_hex(TEAL), LV_PART_INDICATOR);
    lv_obj_set_scroll_chain(s, false);
    lv_obj_add_event_cb(s, on_slider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s, on_slider, LV_EVENT_RELEASED, NULL);
    return s;
}

static void on_voice(lv_event_t *e)
{
    (void)e;
    if (s_nvoices > 1) act(UI_ACT_VOICE, s_voices[(s_voice_i + 1) % s_nvoices], 0);
}

/* ---------- Wi-Fi: the networks in range, and a keyboard for a new one's password ---------- */

/* Six big keys across: a QWERTY row of ten would make each key under 3 mm wide. */
#define KEY_UP LV_SYMBOL_UP
#define KEY_DEL LV_SYMBOL_BACKSPACE
static const char *const LOWER[] = {
    "a", "b", "c", "d", "e", "f", "\n", "g", "h", "i", "j", "k", "l", "\n", "m", "n", "o", "p", "q", "r", "\n",
    "s", "t", "u", "v", "w", "x", "\n", "y", "z", "-", KEY_UP, "123", KEY_DEL, ""};
static const char *const UPPER[] = {
    "A", "B", "C", "D", "E", "F", "\n", "G", "H", "I", "J", "K", "L", "\n", "M", "N", "O", "P", "Q", "R", "\n",
    "S", "T", "U", "V", "W", "X", "\n", "Y", "Z", "_", KEY_UP, "123", KEY_DEL, ""};
static const char *const DIGITS[] = {
    "1", "2", "3", "4", "5", "6", "\n", "7", "8", "9", "0", "-", "_", "\n", "!", "@", "#", "$", "%", "&", "\n",
    "*", "+", "=", "?", ".", ",", "\n", "(", ")", "/", "#+=", "abc", KEY_DEL, ""};
static const char *const MARKS[] = {
    "[", "]", "{", "}", "<", ">", "\n", ":", ";", "'", "\"", "`", "~", "\n", "^", "|", "\\", "/", "(", ")", "\n",
    "space", "\n", "123", "abc", KEY_DEL, ""};
static enum { CAPS_OFF, CAPS_ONCE, CAPS_LOCK } s_caps;

static void show_keys(const char *const *map)
{
    lv_buttonmatrix_set_map(s_keys, map);
    lv_buttonmatrix_set_button_ctrl_all(s_keys, LV_BUTTONMATRIX_CTRL_CLICK_TRIG); /* on lifting: slide to correct */
}

static void show_typed(void)
{
    lv_label_set_text(s_pass, s_typed[0] ? s_typed : "Password");
    lv_obj_set_style_text_color(s_pass, lv_color_hex(s_typed[0] ? TEXT : SOFT), 0);
    lv_obj_update_layout(s_pass);
    bool over = lv_obj_get_width(s_pass) > lv_obj_get_width(s_pass_box) - 28; /* a long one shows its end */
    lv_obj_align(s_pass, over ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, over ? -14 : 14, 0);
    lv_obj_set_style_bg_color(s_join, lv_color_hex(strlen(s_typed) >= 8 ? 0x12857D : 0x26323F), 0);
}

static void on_key(lv_event_t *e)
{
    (void)e;
    uint32_t i = lv_buttonmatrix_get_selected_button(s_keys);
    const char *k = i == LV_BUTTONMATRIX_BUTTON_NONE ? NULL : lv_buttonmatrix_get_button_text(s_keys, i);
    if (!k) return;
    size_t n = strlen(s_typed);
    if (strcmp(k, KEY_DEL) == 0) {
        if (n) s_typed[n - 1] = 0;
    } else if (strcmp(k, KEY_UP) == 0) { /* once for one capital, twice to stay */
        s_caps = (s_caps + 1) % 3;
        show_keys(s_caps ? UPPER : LOWER);
        lv_obj_set_style_text_color(s_keys, lv_color_hex(s_caps == CAPS_LOCK ? TEAL : TEXT), LV_PART_ITEMS);
        return;
    } else if (strcmp(k, "123") == 0) {
        show_keys(DIGITS);
        return;
    } else if (strcmp(k, "#+=") == 0) {
        show_keys(MARKS);
        return;
    } else if (strcmp(k, "abc") == 0) {
        show_keys(s_caps ? UPPER : LOWER);
        return;
    } else {
        if (n + 1 >= sizeof(s_typed)) return;
        s_typed[n] = strcmp(k, "space") == 0 ? ' ' : k[0];
        s_typed[n + 1] = 0;
        if (s_caps == CAPS_ONCE && k[0] >= 'A' && k[0] <= 'Z') {
            s_caps = CAPS_OFF;
            show_keys(LOWER);
        }
    }
    show_typed();
}

static void show_list(void)
{
    memset(s_typed, 0, sizeof(s_typed));
    if (s_keys) { /* made when wanted: LVGL's memory is small */
        lv_label_set_text(s_pass, "");
        lv_obj_delete(s_keys);
        lv_obj_delete(s_pass_box);
        lv_obj_delete(s_join);
        s_keys = NULL;
    }
    lv_label_set_text(s_net_title, "Wi-Fi");
    lv_obj_set_hidden(s_net_list, false);
    lv_obj_set_hidden(s_rescan, false);
}

static void close_wifi(void)
{
    if (lv_obj_is_hidden(s_net_page)) return;
    show_list();
    lv_obj_clean(s_net_list);
    lv_obj_set_hidden(s_net_page, true);
}

static void on_wifi_back(lv_event_t *e)
{
    (void)e;
    if (s_keys) show_list();
    else close_wifi();
}

static void on_wifi_gesture(lv_event_t *e)
{
    if (!s_keys && lv_indev_get_gesture_dir(lv_indev_active()) == LV_DIR_RIGHT) on_wifi_back(e);
}

static void on_join(lv_event_t *e)
{
    (void)e;
    if (strlen(s_typed) < 8) return; /* no WPA password is shorter */
    act_text(UI_ACT_WIFI_JOIN, s_pass_id, 1, s_typed);
    show_list();
}

static void ask_password(int i)
{
    snprintf(s_pass_id, sizeof(s_pass_id), "%s", s_net_id[i]);
    lv_label_set_text(s_net_title, s_net_name[i]);
    lv_obj_set_hidden(s_net_list, true);
    lv_obj_set_hidden(s_rescan, true);
    s_pass_box = box(s_net_page, UI_W - 16 - 16 - 96 - 8, 52, CARD, 16);
    lv_obj_set_pos(s_pass_box, 16, 66);
    s_pass = text(s_pass_box, &lv_font_montserrat_24, SOFT, "");
    s_join = button(s_net_page, "Join", 0x26323F, 96, on_join, NULL);
    lv_obj_set_height(s_join, 52);
    lv_obj_set_pos(s_join, UI_W - 16 - 96, 66);
    s_keys = lv_buttonmatrix_create(s_net_page);
    lv_obj_remove_style_all(s_keys);
    lv_obj_set_size(s_keys, UI_W - 8, 296);
    lv_obj_set_pos(s_keys, 4, 126);
    lv_obj_set_style_pad_gap(s_keys, 6, 0);
    lv_obj_set_style_text_font(s_keys, &lv_font_montserrat_24, LV_PART_ITEMS);
    lv_obj_set_style_text_color(s_keys, lv_color_hex(TEXT), LV_PART_ITEMS);
    lv_obj_set_style_radius(s_keys, 12, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(s_keys, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_keys, lv_color_hex(CARD_ON), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_keys, lv_color_hex(TEAL), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_add_event_cb(s_keys, on_key, LV_EVENT_VALUE_CHANGED, NULL);
    s_caps = CAPS_OFF;
    show_keys(LOWER);
    show_typed();
}

static void on_net(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_net_tap[i] == UI_NET_ASK) ask_password(i);
    else if (s_net_tap[i] == UI_NET_JOIN) act(UI_ACT_WIFI_JOIN, s_net_id[i], 0);
}

static void on_rescan(lv_event_t *e)
{
    (void)e;
    act(UI_ACT_WIFI_SCAN, NULL, 0);
}

static void on_wifi_open(lv_event_t *e)
{
    list_note(s_net_list, "Searching");
    lv_obj_set_hidden(s_net_page, false);
    on_rescan(e);
}

static void make_wifi(lv_obj_t *scr)
{
    s_net_page = box(scr, UI_W, UI_H, 0x000000, 0);
    lv_obj_set_gesture_bubble(s_net_page, false);
    lv_obj_add_event_cb(s_net_page, on_wifi_gesture, LV_EVENT_GESTURE, NULL);
    s_net_list = list_page(s_net_page, "");
    s_net_title = lv_obj_get_child(s_net_page, 0);
    lv_label_set_long_mode(s_net_title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(s_net_title, UI_W - 136, lv_font_get_line_height(&lv_font_montserrat_28));
    lv_obj_set_style_text_align(s_net_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_net_title, "Wi-Fi");
    lv_obj_set_height(s_net_list, UI_H - 66);
    lv_obj_t *b = button(s_net_page, LV_SYMBOL_LEFT, 0x000000, 64, on_wifi_back, NULL);
    lv_obj_set_pos(b, 8, 2);
    s_rescan = button(s_net_page, LV_SYMBOL_REFRESH, 0x000000, 64, on_rescan, NULL);
    lv_obj_set_pos(s_rescan, UI_W - 72, 2);
    lv_obj_set_hidden(s_net_page, true);
}

void ui_set_networks(const ui_net_t *nets, int n, bool scanning, const char *using_name)
{
    bsp_display_lock(UINT32_MAX);
    lv_label_set_text(s_net, using_name[0] ? using_name : "Not connected");
    if (n > UI_NETS) n = UI_NETS;
    if (!lv_obj_is_hidden(s_net_page) && !s_keys) { /* a list that changed under the keyboard would lose the place */
        int y = lv_obj_get_scroll_y(s_net_list);
        static char top[33];
        if (n && strcmp(top, nets[0].id) != 0) { /* another network came to the top: show it */
            strcpy(top, nets[0].id);
            y = 0;
        }
        lv_obj_set_style_text_opa(s_rescan, scanning ? LV_OPA_40 : LV_OPA_COVER, 0);
        if (!n) list_note(s_net_list, scanning ? "Searching" : "No networks found");
        else lv_obj_clean(s_net_list);
        for (int i = 0; i < n; i++) {
            strcpy(s_net_id[i], nets[i].id);
            strcpy(s_net_name[i], nets[i].name);
            s_net_tap[i] = nets[i].tap;
            card(s_net_list, nets[i].name, nets[i].sub, nets[i].dot, on_net, (void *)(intptr_t)i);
        }
        if (n) {
            lv_obj_t *l = text(s_net_list, &lv_font_montserrat_20, SOFT, "5 GHz networks don't show here");
            lv_obj_set_style_pad_bottom(l, 24, 0);
        }
        lv_obj_update_layout(s_net_list);
        lv_obj_scroll_to_y(s_net_list, y, LV_ANIM_OFF);
    }
    bsp_display_unlock();
}

/* A settings row: its name on the left, what it is set to on the right. */
static lv_obj_t *row(const char *name, int y, lv_event_cb_t cb)
{
    lv_obj_t *b = box(s_quick, UI_W - 56, 64, CARD_ON, 32);
    lv_obj_set_pos(b, 28, y);
    lv_obj_set_style_bg_opa(b, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_align(text(b, &lv_font_montserrat_24, TEXT, name), LV_ALIGN_LEFT_MID, 24, 0);
    lv_obj_t *v = text(b, &lv_font_montserrat_24, TEAL, "-");
    lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(v, UI_W - 56 - 48 - 80, lv_font_get_line_height(&lv_font_montserrat_24));
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(v, LV_ALIGN_RIGHT_MID, -24, 0);
    return v;
}

/* ---------- power off: asked first, so a stray touch cannot do it ---------- */

static void off_page(const char *title, const char *note, bool buttons)
{
    lv_label_set_text(s_off_title, title);
    lv_label_set_text(s_off_note, note);
    lv_obj_set_hidden(s_off_yes, !buttons);
    lv_obj_set_hidden(s_off_no, !buttons);
    lv_obj_set_hidden(s_off, false);
}

static void close_off(void)
{
    lv_obj_set_hidden(s_off, true);
}

static void on_off_open(lv_event_t *e)
{
    (void)e;
    off_page("Power off?", "Hold the bottom button\nto turn it back on", true);
}

static void on_off_no(lv_event_t *e)
{
    (void)e;
    close_off();
}

static void on_off_yes(lv_event_t *e)
{
    (void)e;
    off_page("Powering off", "", false);
    act(UI_ACT_POWER_OFF, NULL, 0);
}

void ui_power_off_failed(void)
{
    bsp_display_lock(UINT32_MAX);
    off_page("Still on", "It didn't power off.\nTry again", true);
    bsp_display_unlock();
}

static void make_off(lv_obj_t *scr)
{
    s_off = box(scr, UI_W, UI_H, 0x000000, 0);
    lv_obj_set_gesture_bubble(s_off, false);
    s_off_title = text(s_off, &lv_font_montserrat_28, TEXT, "");
    lv_obj_align(s_off_title, LV_ALIGN_TOP_MID, 0, 84);
    s_off_note = text(s_off, &lv_font_montserrat_24, SOFT, "");
    lv_obj_set_style_text_align(s_off_note, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_off_note, LV_ALIGN_TOP_MID, 0, 136);
    s_off_yes = button(s_off, LV_SYMBOL_POWER "  Power off", 0xB23A3A, UI_W - 56, on_off_yes, NULL);
    lv_obj_set_pos(s_off_yes, 28, 246);
    s_off_no = button(s_off, "Cancel", CARD_ON, UI_W - 56, on_off_no, NULL);
    lv_obj_set_pos(s_off_no, 28, 326);
    close_off();
}

static void make_quick(void)
{
    lv_obj_align(text(s_quick, &lv_font_montserrat_28, TEXT, "Settings"), LV_ALIGN_TOP_MID, 0, 20);
    lv_obj_set_pos(button(s_quick, LV_SYMBOL_POWER, 0x000000, 64, on_off_open, NULL), UI_W - 72, 2);
    s_vol = slider("Volume", 62, 0);
    s_bri = slider("Brightness", 156, 20);
    s_net = row("Wi-Fi", 262, on_wifi_open);
    lv_label_set_text(s_net, "Not connected");
    s_voice = row("Voice", 338, on_voice);
    lv_obj_align(box(s_quick, 72, 6, 0x4A5868, 3), LV_ALIGN_BOTTOM_MID, 0, -20); /* swipe back up */
}

void ui_set_levels(int volume, int brightness)
{
    bsp_display_lock(UINT32_MAX);
    lv_slider_set_value(s_vol, volume, LV_ANIM_OFF);
    lv_slider_set_value(s_bri, brightness, LV_ANIM_OFF);
    ui_set_brightness(brightness);
    bsp_display_unlock();
}

void ui_add_voice(const char *name, bool first)
{
    bsp_display_lock(UINT32_MAX);
    if (first) s_nvoices = 0;
    if (s_nvoices < UI_VOICES) snprintf(s_voices[s_nvoices++], sizeof(s_voices[0]), "%s", name);
    bsp_display_unlock();
}

void ui_set_voice(const char *name)
{
    bsp_display_lock(UINT32_MAX);
    for (int i = 0; i < s_nvoices; i++)
        if (strcmp(s_voices[i], name) == 0) s_voice_i = i;
    lv_label_set_text(s_voice, name);
    bsp_display_unlock();
}

/* ---------- moving between pages ---------- */

static void on_page(lv_event_t *e)
{
    (void)e;
    static lv_obj_t *last;
    lv_obj_t *t = lv_tileview_get_tile_active(s_tv);
    if (t == last) return; /* LVGL reports some swipes twice */
    last = t;
    lv_obj_t *order[2] = {s_chats, s_home};
    for (int i = 0; i < 2; i++)
        lv_obj_set_style_bg_color(s_dots[i], lv_color_hex(order[i] == t ? 0xC4CEDA : 0x36424F), 0);
    for (int i = 0; i < 2; i++) lv_obj_set_hidden(s_dots[i], t == s_quick);
    if (t == s_chats) act(UI_ACT_LIST_CHATS, NULL, 0);
}

void pages_home(bool animate)
{
    close_wifi();
    close_off();
    if (lv_tileview_get_tile_active(s_tv) != s_home || !pages_at_home())
        lv_tileview_set_tile(s_tv, s_home, animate ? LV_ANIM_ON : LV_ANIM_OFF);
}

bool pages_at_home(void)
{
    return lv_obj_get_scroll_x(s_tv) == UI_W && lv_obj_get_scroll_y(s_tv) == UI_H;
}

void pages_state(puck_state_t st)
{
    if (st == PUCK_LISTENING) pages_home(true); /* talking always shows the globe */
}

lv_obj_t *pages_init(lv_obj_t *scr)
{
    s_tv = lv_tileview_create(scr);
    lv_obj_remove_style_all(s_tv);
    lv_obj_set_size(s_tv, UI_W, UI_H);
    lv_obj_set_scrollbar_mode(s_tv, LV_SCROLLBAR_MODE_OFF);
    s_quick = lv_tileview_add_tile(s_tv, 1, 0, LV_DIR_BOTTOM);
    s_chats = lv_tileview_add_tile(s_tv, 0, 1, LV_DIR_RIGHT);
    s_home = lv_tileview_add_tile(s_tv, 1, 1, LV_DIR_LEFT | LV_DIR_TOP);
    lv_obj_set_scrollable(s_home, false);
    s_chat_list = list_page(s_chats, "Conversations");
    list_note(s_chat_list, "Loading");
    make_quick();
    for (int i = 0; i < 2; i++) {
        s_dots[i] = box(scr, 8, 8, i == 1 ? 0xC4CEDA : 0x36424F, 4);
        lv_obj_set_clickable(s_dots[i], false);
        lv_obj_align(s_dots[i], LV_ALIGN_BOTTOM_MID, i * 20 - 10, -10);
    }
    make_wifi(scr);
    make_off(scr);
    lv_obj_update_layout(s_tv);
    lv_tileview_set_tile(s_tv, s_home, LV_ANIM_OFF);
    lv_obj_add_event_cb(s_tv, on_page, LV_EVENT_VALUE_CHANGED, NULL);
    return s_home;
}
