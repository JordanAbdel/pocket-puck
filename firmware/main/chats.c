#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "chats.h"

static const char *TAG = "chats";
#define KEEP UI_ITEMS
#define HISTORY_MAX 12000 /* characters; the oldest turns drop out */

typedef struct {
    uint32_t id;
    int64_t at; /* when it was last used; 0 = the clock was not set */
    char title[84];
} info_t;

static nvs_handle_t s_h;
static info_t s_info[KEEP]; /* the newest first */
static int s_n;
static uint32_t s_open; /* 0 = a new one */
static char *s_history;

static void key_of(char out[16], uint32_t id) { snprintf(out, 16, "c%lx", (unsigned long)id); }

void chats_init(void)
{
    s_history = heap_caps_calloc(1, 1, MALLOC_CAP_SPIRAM);
    esp_err_t err = nvs_flash_init_partition("chats");
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase_partition("chats");
        err = nvs_flash_init_partition("chats");
    }
    if (err == ESP_OK) err = nvs_open_from_partition("chats", "chats", NVS_READWRITE, &s_h);
    if (err != ESP_OK) { /* talking still works; nothing is kept */
        ESP_LOGE(TAG, "no storage: %s", esp_err_to_name(err));
        return;
    }
    size_t len = sizeof(s_info);
    if (nvs_get_blob(s_h, "index", s_info, &len) == ESP_OK) s_n = len / sizeof(*s_info);
}

const char *chats_history(void) { return s_history; }

static void set_history(char *s)
{
    free(s_history);
    s_history = s ? s : heap_caps_calloc(1, 1, MALLOC_CAP_SPIRAM);
}

void chats_new(void)
{
    s_open = 0;
    set_history(NULL);
}

bool chats_open(uint32_t id)
{
    char key[16];
    size_t len = 0;
    key_of(key, id);
    if (!s_h || nvs_get_blob(s_h, key, NULL, &len) != ESP_OK) return false;
    char *s = heap_caps_calloc(1, len + 1, MALLOC_CAP_SPIRAM);
    if (!s || nvs_get_blob(s_h, key, s, &len) != ESP_OK) {
        free(s);
        return false;
    }
    set_history(s);
    s_open = id;
    return true;
}

static cJSON *item(const char *role, const char *text)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "role", role);
    cJSON_AddStringToObject(m, "content", text);
    return m;
}

void chats_add(const char *user, const char *reply)
{
    size_t len = strlen(s_history) + 3;
    char *all = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (!all) return;
    snprintf(all, len, "[%s]", s_history);
    cJSON *a = cJSON_Parse(all);
    free(all);
    if (!a) a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, item("user", user));
    cJSON_AddItemToArray(a, item("assistant", reply));
    char *s = cJSON_PrintUnformatted(a);
    while (s && strlen(s) > HISTORY_MAX && cJSON_GetArraySize(a) > 2) {
        cJSON_DeleteItemFromArray(a, 0);
        cJSON_DeleteItemFromArray(a, 0);
        free(s);
        s = cJSON_PrintUnformatted(a);
    }
    cJSON_Delete(a);
    if (!s) return;
    len = strlen(s);
    memmove(s, s + 1, len - 2); /* without the [ ] */
    s[len - 2] = 0;
    set_history(s);
    if (!s_h) return;

    int i = 0;
    while (i < s_n && s_info[i].id != s_open) i++;
    info_t me = {0};
    if (s_open && i < s_n) {
        me = s_info[i];
    } else { /* a new one takes the oldest one's place when the list is full */
        for (int k = 0; k < s_n; k++)
            if (s_info[k].id > me.id) me.id = s_info[k].id;
        me.id++;
        snprintf(me.title, sizeof(me.title), "%s", user);
        if (s_n == KEEP) {
            char old[16];
            key_of(old, s_info[KEEP - 1].id);
            nvs_erase_key(s_h, old);
            i = KEEP - 1;
        } else {
            i = s_n++;
        }
    }
    time_t now = time(NULL);
    me.at = now > 1700000000 ? now : 0;
    memmove(s_info + 1, s_info, i * sizeof(*s_info));
    s_info[0] = me;
    s_open = me.id;
    char key[16];
    key_of(key, me.id);
    esp_err_t err = nvs_set_blob(s_h, key, s_history, strlen(s_history));
    if (err == ESP_OK) err = nvs_set_blob(s_h, "index", s_info, s_n * sizeof(*s_info));
    if (err == ESP_OK) err = nvs_commit(s_h);
    if (err != ESP_OK) ESP_LOGE(TAG, "not saved: %s", esp_err_to_name(err));
}

int chats_list(ui_item_t *items)
{
    time_t now = time(NULL);
    for (int i = 0; i < s_n; i++) {
        ui_item_t *it = &items[i];
        snprintf(it->id, sizeof(it->id), "%lu", (unsigned long)s_info[i].id);
        snprintf(it->name, sizeof(it->name), "%s", s_info[i].title);
        it->on = s_info[i].id == s_open;
        long mins = (long)((now - s_info[i].at) / 60);
        if (!s_info[i].at || mins < 0) snprintf(it->sub, sizeof(it->sub), "Earlier");
        else if (mins < 1) snprintf(it->sub, sizeof(it->sub), "Just now");
        else if (mins < 60) snprintf(it->sub, sizeof(it->sub), "%ld min ago", mins);
        else if (mins < 48 * 60) snprintf(it->sub, sizeof(it->sub), "%ld h ago", mins / 60);
        else snprintf(it->sub, sizeof(it->sub), "%ld days ago", mins / 1440);
    }
    return s_n;
}
