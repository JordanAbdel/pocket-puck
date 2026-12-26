/* Device settings in NVS (namespace "gadget"). Secrets (Wi-Fi password, ChatGPT sign-in, speech
 * key) are written over USB by tools/chatgpt_setup.py, never built in.
 * tools/flash.sh --encrypt builds with NVS encryption on (sdkconfig.secure). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "app.h"
#include "settings.h"
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#endif

static const char *TAG = "settings";
static const char *NS = "gadget";

gadget_settings_t g_settings;
int g_volume = CONFIG_GADGET_SPEAKER_VOLUME, g_brightness = 80;

wifi_net_t g_nets[WIFI_NETS];
int g_nnets;

#define K(name, secret) {#name, g_settings.name, sizeof(g_settings.name), secret}
static const struct {
    const char *key;
    char *value;
    size_t size;
    bool secret;
} KEYS[] = {
    K(wifi_ssid, false), K(wifi_pass, true), K(client_id, false), K(host_id, false), K(refresh, true), K(model, false),
    K(stt_url, false), K(stt_key, true), K(stt_model, false), K(place, false), K(tz, false), K(voice, false),
};
#define NKEYS (sizeof(KEYS) / sizeof(KEYS[0]))

static int index_of(const char *key)
{
    for (int i = 0; i < (int)NKEYS; i++)
        if (strcmp(KEYS[i].key, key) == 0) return i;
    return -1;
}

esp_err_t settings_save_nets(const wifi_net_t *nets, int n)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, "nets", nets, n * sizeof(*nets));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

/* USB setup writes wifi_ssid and wifi_pass, as did versions that knew a single network. */
static void load_nets(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    size_t len = sizeof(g_nets);
    if (nvs_get_blob(h, "nets", g_nets, &len) == ESP_OK) g_nnets = len / sizeof(*g_nets);
    if (g_settings.wifi_ssid[0]) {
        int i = 0;
        while (i < g_nnets && strcmp(g_nets[i].ssid, g_settings.wifi_ssid) != 0) i++;
        if (i == g_nnets) i = g_nnets < WIFI_NETS ? g_nnets++ : WIFI_NETS - 1;
        memmove(g_nets + 1, g_nets, i * sizeof(*g_nets));
        strlcpy(g_nets[0].ssid, g_settings.wifi_ssid, sizeof(g_nets[0].ssid));
        strlcpy(g_nets[0].pass, g_settings.wifi_pass, sizeof(g_nets[0].pass));
        if (settings_save_nets(g_nets, g_nnets) == ESP_OK) {
            nvs_erase_key(h, "wifi_ssid");
            nvs_erase_key(h, "wifi_pass");
            nvs_commit(h);
        }
    }
    nvs_close(h);
    memset(g_settings.wifi_pass, 0, sizeof(g_settings.wifi_pass));
    g_settings.wifi_ssid[0] = 0;
}

esp_err_t settings_load(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    memset(&g_settings, 0, sizeof(g_settings));
    strcpy(g_settings.stt_url, "https://api.groq.com/openai/v1/audio/transcriptions");
    strcpy(g_settings.stt_model, "whisper-large-v3-turbo");
    strcpy(g_settings.tz, "AEST-10AEDT,M10.1.0,M4.1.0/3");
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return ESP_OK; /* nothing saved yet */
    for (int i = 0; i < (int)NKEYS; i++) {
        size_t len = KEYS[i].size;
        nvs_get_str(h, KEYS[i].key, KEYS[i].value, &len);
    }
    uint8_t v;
    if (nvs_get_u8(h, "volume", &v) == ESP_OK && v <= 100) g_volume = v;
    if (nvs_get_u8(h, "bright", &v) == ESP_OK && v >= 20 && v <= 100) g_brightness = v;
    nvs_close(h);
    load_nets();
    return ESP_OK;
}

void settings_save_levels(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "volume", (uint8_t)g_volume);
    nvs_set_u8(h, "bright", (uint8_t)g_brightness);
    nvs_set_str(h, "voice", g_settings.voice);
    nvs_commit(h);
    nvs_close(h);
}

esp_err_t settings_set(const char *key, const char *value)
{
    int i = index_of(key);
    if (i < 0 || strlen(value) >= KEYS[i].size) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, key, value);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err == ESP_OK) strcpy(KEYS[i].value, value);
    return err;
}

esp_err_t settings_wipe(void)
{
    /* The whole partitions, not just our keys: an erased entry would stay readable in flash. */
    nvs_flash_deinit();
    nvs_flash_deinit_partition("chats");
    esp_err_t a = nvs_flash_erase(), b = nvs_flash_erase_partition("chats");
    return a != ESP_OK ? a : b;
}

/* ---- USB serial setup console ----
 * Lines: "set <key> <value>", "show", "wipe", "reboot". Values may contain spaces.
 * Secrets are never echoed back; "show" prints only whether they are set. */
static void console_task(void *arg)
{
    static char line[2200]; /* a sign-in is long */
    size_t n = 0;
    printf("\nGADGET READY (type: show | set <key> <value> | wipe | reboot)\n");
    for (;;) {
        int c = getchar();
        if (c == EOF) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (c != '\n' && c != '\r') {
            if (n < sizeof(line) - 1) line[n++] = (char)c;
            continue;
        }
        line[n] = 0;
        n = 0;
        if (!line[0]) continue;
        if (strncmp(line, "set ", 4) == 0) {
            char *key = line + 4, *val = strchr(key, ' ');
            if (!val) {
                printf("ERR usage: set <key> <value>\n");
                continue;
            }
            *val++ = 0;
            esp_err_t err = settings_set(key, val);
            printf(err == ESP_OK ? "OK %s\n" : "ERR %s\n", key);
        } else if (strcmp(line, "show") == 0) {
            for (int i = 0; i < (int)NKEYS; i++)
                printf("%s = %s\n", KEYS[i].key, !KEYS[i].secret ? KEYS[i].value : KEYS[i].value[0] ? "(set)" : "(empty)");
            printf("remembered networks = %d\n", g_nnets);
            printf("OK show\n");
        } else if (strcmp(line, "wipe") == 0) {
            printf(settings_wipe() == ESP_OK ? "OK wipe\n" : "ERR wipe\n");
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
#if CONFIG_GADGET_TEST
        } else if (strncmp(line, "talk ", 5) == 0) {
            app_test_talk(atoi(line + 5));
            printf("OK talk\n");
        } else if (strncmp(line, "say ", 4) == 0) {
            app_test_say(line + 4);
            printf("OK say\n");
#endif
        } else if (strcmp(line, "reboot") == 0) {
            printf("OK reboot\n");
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(200));
            esp_restart();
        } else {
            printf("ERR unknown command\n");
        }
        fflush(stdout);
    }
}

void settings_console_start(void)
{
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    /* Blocking reads from the USB serial port instead of polling. */
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size = 4096; /* room for a whole sign-in line */
    if (usb_serial_jtag_driver_install(&cfg) == ESP_OK) usb_serial_jtag_vfs_use_driver();
#endif
    xTaskCreate(console_task, "console", 4096, NULL, 3, NULL);
    ESP_LOGI(TAG, "setup console on USB serial");
}
