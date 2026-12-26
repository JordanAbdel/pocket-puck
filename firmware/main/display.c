/* Screen, touch and LVGL for the Waveshare ESP32-S3-Touch-AMOLED-1.8.
 *
 * Not bsp_display_start(): Waveshare's BSP 2.0.3 hands this QSPI panel to
 * lvgl_port_add_disp_rgb(), which registers RGB-panel callbacks on it. That writes
 * into the CO5300 panel object as if it were an RGB panel, and LVGL then waits for
 * a vsync that a QSPI panel never sends. So the BSP builds the panel and touch, and
 * this file adds them to LVGL the plain way, as an SPI panel. */
#include "esp_lcd_touch.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "bsp/touch.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "src/lvgl_private.h" /* display_send borrows its two buffers */
#include "display.h"

static const char *TAG = "display";
#define LINES 20 /* rows LVGL draws at a time, two buffers in DMA memory: 29 KB of scarce internal RAM */

static lv_indev_t *s_touch;
static lv_display_t *s_disp;
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;

/* The panel takes areas that start on an even pixel and are an even size. */
static void rounder(lv_event_t *e)
{
    lv_area_t *a = lv_event_get_param(e);
    a->x1 &= ~1;
    a->y1 &= ~1;
    a->x2 |= 1;
    a->y2 |= 1;
}

lv_display_t *display_start(void)
{
    lvgl_port_cfg_t port = ESP_LVGL_PORT_INIT_CONFIG();
    port.task_affinity = 1; /* core 0 is for Wi-Fi */
    port.timer_period_ms = 1; /* LVGL's clock: in the usual 5 ms steps, frames start late and unevenly */
    if (lvgl_port_init(&port) != ESP_OK) return NULL;

    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_io_handle_t io;
    bsp_display_config_t cfg = {0};
    if (bsp_display_new(&cfg, &panel, &io) != ESP_OK) return NULL;

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io,
        .panel_handle = panel,
        .buffer_size = BSP_LCD_H_RES * LINES,
        .double_buffer = true,
        .hres = BSP_LCD_H_RES,
        .vres = BSP_LCD_V_RES,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {.buff_dma = true, .swap_bytes = true},
    };
    lv_display_t *disp = lvgl_port_add_disp(&disp_cfg);
    if (!disp) return NULL;
    s_disp = disp;
    s_panel = panel;
    s_io = io;
    lv_timer_set_period(lv_display_get_refr_timer(disp), 1); /* redraw as soon as something changes */
    lv_display_add_event_cb(disp, rounder, LV_EVENT_INVALIDATE_AREA, NULL);

    esp_lcd_touch_handle_t tp;
    if (bsp_touch_new(NULL, &tp) == ESP_OK) { /* FT3168 (V1) or CST820 (V2), whichever answers */
        const lvgl_port_touch_cfg_t tcfg = {.disp = disp, .handle = tp};
        s_touch = lvgl_port_add_touch(&tcfg);
    } else {
        ESP_LOGW(TAG, "no touch chip found");
    }
    ESP_LOGI(TAG, "%dx%d screen ready", BSP_LCD_H_RES, BSP_LCD_V_RES);
    return disp;
}

/* Waits until everything sent has left its buffer: a command goes only once the queue is empty. */
static void wait_sent(void)
{
    esp_lcd_panel_io_tx_param(s_io, -1, NULL, 0);
}

void display_send(int x, int y, int w, int h, int first_row, void (*row)(uint16_t *out, int y))
{
    uint16_t *buf[2] = {(uint16_t *)s_disp->buf_1->data, (uint16_t *)s_disp->buf_2->data};
    int rows = BSP_LCD_H_RES * LINES / w & ~1;
    wait_sent();
    for (int at = 0, b = 0; at < h; at += rows, b = !b) {
        int n = h - at < rows ? h - at : rows;
        for (int i = 0; i < n; i++) row(buf[b] + i * w, first_row + at + i);
        lv_draw_rgb565_swap(buf[b], n * w);
        /* Sends in the background, but first waits for the strip before it: so the other buffer is free. */
        esp_lcd_panel_draw_bitmap(s_panel, x, y + at, x + w, y + at + n, buf[b]);
    }
    wait_sent();
}

lv_indev_t *display_touch(void)
{
    return s_touch;
}
