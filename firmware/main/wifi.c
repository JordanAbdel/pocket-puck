#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "settings.h"
#include "wifi.h"

static const char *TAG = "wifi";
#define GOT_IP BIT0
#define LOST BIT1
#define ASKED BIT2 /* the settings page wants something */
#define JOIN_MS 15000
#define SCAN_RECORDS 40

static EventGroupHandle_t s_ev;
static SemaphoreHandle_t s_lock; /* guards g_nets, the request and s_name */
static wifi_changed_cb_t s_changed;
static volatile bool s_up, s_scan_asked, s_save;
static volatile uint32_t s_gen;
static volatile int s_reason;
static esp_netif_ip_info_t s_ip;
static char s_name[33];
static bool s_join_asked, s_join_has_pass;
static char s_join_ssid[33], s_join_pass[65];
static wifi_seen_t *s_seen; /* what the last scan found; the Wi-Fi task's own */
static int s_nseen;

#define LOCK() xSemaphoreTake(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_lock)

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_up = false;
        int reason = ((wifi_event_sta_disconnected_t *)data)->reason;
        if (reason == WIFI_REASON_ASSOC_LEAVE) return; /* we hung up ourselves */
        s_reason = reason;
        xEventGroupSetBits(s_ev, LOST);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_ip = ((ip_event_got_ip_t *)data)->ip_info;
        s_up = true;
        s_gen++;
        xEventGroupSetBits(s_ev, GOT_IP);
        ESP_LOGI(TAG, "got " IPSTR, IP2STR(&s_ip.ip));
    }
}

/* ---------- the list on the settings page ---------- */

static int find_saved(const char *ssid) /* with the lock held */
{
    for (int i = 0; i < g_nnets; i++)
        if (strcmp(g_nets[i].ssid, ssid) == 0) return i;
    return -1;
}

static wifi_seen_t *seen(const char *ssid)
{
    for (int i = 0; i < s_nseen; i++)
        if (strcmp(s_seen[i].ssid, ssid) == 0) return &s_seen[i];
    return NULL;
}

static void publish(bool scanning)
{
    LOCK();
    for (int i = 0; i < s_nseen; i++) s_seen[i].saved = find_saved(s_seen[i].ssid) >= 0;
    UNLOCK();
    if (s_changed) s_changed(s_seen, s_nseen, scanning);
}

/* The network being joined goes to the top, where its progress can be read. */
static void set_status(const char *ssid, int status)
{
    wifi_seen_t me = {0};
    wifi_seen_t *at = seen(ssid);
    if (at) {
        me = *at;
    } else {
        snprintf(me.ssid, sizeof(me.ssid), "%s", ssid);
        if (s_nseen < WIFI_SEEN_MAX) s_nseen++;
        at = &s_seen[s_nseen - 1];
    }
    for (int i = 0; i < s_nseen; i++) /* one at a time is joined or joining; an old failure stays readable */
        if (s_seen[i].status == WIFI_JOINING || s_seen[i].status == WIFI_JOINED) s_seen[i].status = WIFI_NOT_JOINED;
    memmove(s_seen + 1, s_seen, (at - s_seen) * sizeof(*s_seen));
    me.status = status;
    s_seen[0] = me;
    publish(false);
}

static void scan(void)
{
    publish(true);
    wifi_scan_config_t cfg = {0};
    esp_err_t err = esp_wifi_scan_start(&cfg, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan: %s", esp_err_to_name(err));
        publish(false);
        return;
    }
    uint16_t n = SCAN_RECORDS;
    wifi_ap_record_t *ap = heap_caps_calloc(n, sizeof(*ap), MALLOC_CAP_SPIRAM);
    if (!ap || esp_wifi_scan_get_ap_records(&n, ap) != ESP_OK) {
        esp_wifi_clear_ap_list();
        n = 0;
    }
    char using[33], wrong[33] = "";
    wifi_name(using, sizeof(using));
    for (int i = 0; i < s_nseen; i++)
        if (s_seen[i].status == WIFI_BAD_PASSWORD) strcpy(wrong, s_seen[i].ssid);
    s_nseen = 0;
    /* Strongest first already. Two passes, so remembered networks always make the list. */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n && s_nseen < WIFI_SEEN_MAX; i++) {
            const char *ssid = (const char *)ap[i].ssid;
            if (!ssid[0] || seen(ssid)) continue; /* hidden, or another access point of the same network */
            LOCK();
            bool saved = find_saved(ssid) >= 0;
            UNLOCK();
            if (pass == 0 && !saved) continue;
            wifi_seen_t *s = &s_seen[s_nseen++];
            memset(s, 0, sizeof(*s));
            snprintf(s->ssid, sizeof(s->ssid), "%s", ssid);
            s->rssi = ap[i].rssi;
            if (strcmp(ssid, wrong) == 0) s->status = WIFI_BAD_PASSWORD;
            wifi_auth_mode_t a = ap[i].authmode;
            s->open = a == WIFI_AUTH_OPEN;
            s->unsupported = !(a == WIFI_AUTH_OPEN || a == WIFI_AUTH_WPA2_PSK || a == WIFI_AUTH_WPA_WPA2_PSK ||
                               a == WIFI_AUTH_WPA3_PSK || a == WIFI_AUTH_WPA2_WPA3_PSK);
        }
    }
    free(ap);
    ESP_LOGI(TAG, "scan: %d access points, %d networks listed", n, s_nseen);
    if (s_up && using[0]) set_status(using, WIFI_JOINED);
    else publish(false);
}

/* ---------- joining ---------- */

static void remember(const char *ssid, const char *pass) /* newest first; the oldest drops off */
{
    LOCK();
    int i = find_saved(ssid);
    if (i != 0 || strcmp(g_nets[0].pass, pass) != 0) {
        wifi_net_t n = {0};
        snprintf(n.ssid, sizeof(n.ssid), "%s", ssid);
        snprintf(n.pass, sizeof(n.pass), "%s", pass);
        if (i < 0) i = g_nnets < WIFI_NETS ? g_nnets++ : WIFI_NETS - 1;
        memmove(g_nets + 1, g_nets, i * sizeof(*g_nets));
        g_nets[0] = n;
        s_save = true;
    }
    UNLOCK();
}

static bool bad_password(int reason)
{
    return reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT || reason == WIFI_REASON_HANDSHAKE_TIMEOUT ||
           reason == WIFI_REASON_AUTH_FAIL || reason == WIFI_REASON_MIC_FAILURE;
}

/* An automatic attempt gives way as soon as the settings page asks for something. */
static bool join(const char *ssid, const char *pass, bool by_hand)
{
    LOCK();
    s_name[0] = 0;
    UNLOCK();
    esp_wifi_disconnect();
    s_up = false;
    vTaskDelay(pdMS_TO_TICKS(100));
    wifi_config_t cfg = {0};
    memcpy(cfg.sta.ssid, ssid, strnlen(ssid, sizeof(cfg.sta.ssid)));
    memcpy(cfg.sta.password, pass, strnlen(pass, sizeof(cfg.sta.password)));
    cfg.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    cfg.sta.pmf_cfg.capable = true;
    cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN; /* the strongest access point, not the first */
    esp_err_t err;
    for (int i = 0; (err = esp_wifi_set_config(WIFI_IF_STA, &cfg)) != ESP_OK && i < 10; i++)
        vTaskDelay(pdMS_TO_TICKS(100)); /* still letting go of the last network */
    memset(&cfg, 0, sizeof(cfg));
    if (err != ESP_OK) ESP_LOGW(TAG, "config: %s", esp_err_to_name(err));
    if (by_hand) set_status(ssid, WIFI_JOINING); /* trying the remembered ones must not shuffle the list */
    s_reason = 0;
    for (int go = 0; err == ESP_OK && go < 2; go++) { /* one lost packet should not read as a wrong password */
        xEventGroupClearBits(s_ev, GOT_IP | LOST);
        if (esp_wifi_connect() != ESP_OK) break;
        EventBits_t b = xEventGroupWaitBits(s_ev, GOT_IP | LOST | (by_hand ? 0 : ASKED), pdFALSE, pdFALSE,
                                            pdMS_TO_TICKS(JOIN_MS));
        if (b & GOT_IP) {
            LOCK();
            snprintf(s_name, sizeof(s_name), "%s", ssid);
            UNLOCK();
            remember(ssid, pass);
            set_status(ssid, WIFI_JOINED);
            return true;
        }
        if (!(b & LOST)) break;
        if (s_reason >= WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY || s_reason == WIFI_REASON_NO_AP_FOUND) break;
    }
    ESP_LOGW(TAG, "could not join (reason %d)", s_reason);
    esp_wifi_disconnect();
    if (by_hand) set_status(ssid, bad_password(s_reason) ? WIFI_BAD_PASSWORD : WIFI_FAILED);
    else publish(false);
    return false;
}

static bool join_saved(const char *ssid)
{
    char pass[65] = "";
    LOCK();
    int i = find_saved(ssid);
    if (i >= 0) snprintf(pass, sizeof(pass), "%s", g_nets[i].pass);
    UNLOCK();
    return i >= 0 && join(ssid, pass, false);
}

static bool asked(void)
{
    return xEventGroupGetBits(s_ev) & ASKED;
}

/* The last network used, then every remembered one in range, strongest first. */
static bool join_any(void)
{
    char last[33] = "", near[WIFI_NETS][33];
    LOCK();
    if (g_nnets) snprintf(last, sizeof(last), "%s", g_nets[0].ssid);
    UNLOCK();
    if (!last[0]) return false;
    if (join_saved(last)) return true; /* directly: quicker than a scan, and finds a hidden network */
    if (asked()) return false;
    scan();
    int n = 0;
    LOCK();
    for (int i = 0; i < s_nseen && n < WIFI_NETS; i++)
        if (find_saved(s_seen[i].ssid) >= 0 && strcmp(s_seen[i].ssid, last) != 0)
            snprintf(near[n++], sizeof(near[0]), "%s", s_seen[i].ssid);
    UNLOCK();
    for (int i = 0; i < n && !asked(); i++)
        if (join_saved(near[i])) return true;
    return false;
}

static void serve_page(void)
{
    char ssid[33], pass[65];
    LOCK();
    xEventGroupClearBits(s_ev, ASKED);
    bool want_join = s_join_asked, want_scan = s_scan_asked;
    s_join_asked = s_scan_asked = false;
    snprintf(ssid, sizeof(ssid), "%s", s_join_ssid);
    snprintf(pass, sizeof(pass), "%s", s_join_pass);
    int i = find_saved(ssid);
    if (!s_join_has_pass && i >= 0) snprintf(pass, sizeof(pass), "%s", g_nets[i].pass);
    memset(s_join_pass, 0, sizeof(s_join_pass));
    UNLOCK();
    if (want_join) join(ssid, pass, true);
    else if (want_scan) scan();
    memset(pass, 0, sizeof(pass));
}

static void wifi_task(void *arg)
{
    int wait_ms = 0;
    for (;;) {
        EventBits_t b = xEventGroupWaitBits(s_ev, ASKED | (s_up ? LOST : 0), pdFALSE, pdFALSE,
                                            s_up ? portMAX_DELAY : pdMS_TO_TICKS(wait_ms));
        if (b & ASKED) {
            serve_page();
            wait_ms = s_up ? 0 : 5000; /* time to read why it failed, or to pick another */
            continue;
        }
        if (s_up) { /* a stale "lost" from before this connection */
            xEventGroupClearBits(s_ev, LOST);
            continue;
        }
        wait_ms = join_any() ? 0 : 5000;
    }
}

/* ---------- called from other tasks ---------- */

esp_err_t wifi_start(wifi_changed_cb_t changed)
{
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    s_ev = xEventGroupCreate();
    s_lock = xSemaphoreCreateMutex();
    s_seen = heap_caps_calloc(WIFI_SEEN_MAX, sizeof(*s_seen), MALLOC_CAP_SPIRAM);
    if (!s_ev || !s_lock || !s_seen) return ESP_ERR_NO_MEM;
    s_changed = changed;
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM)); /* credentials live in our own NVS keys */
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    if (xTaskCreatePinnedToCoreWithCaps(wifi_task, "wifi_pick", 5120, NULL, 5, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS)
        return ESP_ERR_NO_MEM;
    return ESP_OK;
}

void wifi_scan(void)
{
    LOCK();
    s_scan_asked = true;
    xEventGroupSetBits(s_ev, ASKED);
    UNLOCK();
}

void wifi_join(const char *ssid, const char *pass)
{
    LOCK();
    snprintf(s_join_ssid, sizeof(s_join_ssid), "%s", ssid);
    snprintf(s_join_pass, sizeof(s_join_pass), "%s", pass ? pass : "");
    s_join_has_pass = pass != NULL;
    s_join_asked = true;
    xEventGroupSetBits(s_ev, ASKED);
    UNLOCK();
}

void wifi_save_if_needed(void)
{
    if (!s_save) return;
    static wifi_net_t copy[WIFI_NETS];
    LOCK();
    s_save = false;
    int n = g_nnets;
    memcpy(copy, g_nets, sizeof(copy));
    UNLOCK();
    esp_err_t err = settings_save_nets(copy, n);
    memset(copy, 0, sizeof(copy));
    ESP_LOGI(TAG, "%d networks remembered: %s", n, esp_err_to_name(err));
}

bool wifi_up(void) { return s_up; }

uint32_t wifi_generation(void) { return s_gen; }

void wifi_name(char *out, size_t len)
{
    out[0] = 0;
    if (!s_lock) return;
    LOCK();
    snprintf(out, len, "%s", s_up ? s_name : "");
    UNLOCK();
}

void wifi_ip(char *out, size_t len)
{
    snprintf(out, len, IPSTR, IP2STR(&s_ip.ip));
}

int wifi_rssi(void)
{
    wifi_ap_record_t ap;
    return esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
}

void wifi_set_low_latency(bool on)
{
    esp_wifi_set_ps(on ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
}
