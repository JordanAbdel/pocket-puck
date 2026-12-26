/* Pocket puck firmware (own firmware, Option B). Board: Waveshare ESP32-S3-Touch-AMOLED-1.8.
 * Not made or endorsed by Meta, OpenAI or Anthropic. */
#include <string.h>
#include "bsp/esp-bsp.h"
#include "esp_io_expander.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "app.h"
#include "audio.h"
#include "bringup.h"
#include "display.h"
#include "buttons.h"
#include "pmu.h"
#include "settings.h"
#include "ui.h"

static const char *TAG = "main";

static void log_ram(const char *after)
{
    ESP_LOGI(TAG, "internal RAM free after %s: %u", after,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

/* The screen's and touch chip's reset lines sit on the expander (EXIO1, EXIO2):
 * pulse them before the display starts, as Waveshare's demo does. */
static void reset_panel(void)
{
    esp_io_expander_handle_t x = bsp_io_expander_init();
    if (!x) return;
    uint32_t pins = IO_EXPANDER_PIN_NUM_1 | IO_EXPANDER_PIN_NUM_2;
    esp_io_expander_set_dir(x, pins, IO_EXPANDER_OUTPUT);
    esp_io_expander_set_level(x, pins, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    esp_io_expander_set_level(x, pins, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
}

void app_main(void)
{
    ESP_ERROR_CHECK(bsp_i2c_init());
    buttons_init();
    bool bringup = bringup_requested();
    log_ram("start");
    settings_load();
    settings_console_start();

    if (pmu_init(bsp_i2c_get_handle()) != ESP_OK) ESP_LOGW(TAG, "no PMU answer");

    reset_panel();
    if (!display_start()) ESP_LOGE(TAG, "display failed");
    log_ram("display");
    bsp_display_brightness_set(80);
    if (audio_init() != ESP_OK) ESP_LOGE(TAG, "audio failed");

    log_ram("audio");
    if (bringup) {
        bringup_run(); /* never returns */
    }
    ui_init();
    log_ram("ui");
    app_run();
}
