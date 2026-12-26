/* The 1.8's two side buttons. PWR is the talk button: the board reads it through the
 * TCA9554 expander (EXIO4, high while held), as in Waveshare's own demo. The same key
 * also reaches the AXP2101, so holding it 10 s still powers off (see pmu.c). BOOT
 * (GPIO0, low while held) is the second button. Polled every 10 ms with a short debounce.
 * buttons_init() needs the I2C bus (bsp_i2c_init) first. */
#include "bsp/esp-bsp.h"
#include "driver/gpio.h"
#include "esp_io_expander.h"
#include "esp_log.h"
#include "buttons.h"

#define PWR_EXIO IO_EXPANDER_PIN_NUM_4
#define BOOT_GPIO GPIO_NUM_0
#define DEBOUNCE_TICKS 3 /* polls of 10 ms */

static esp_io_expander_handle_t s_exp;
static struct { bool down; int count; } s_btn[BTN_COUNT];

static bool raw(button_t b)
{
    if (b == BTN_AUX) return gpio_get_level(BOOT_GPIO) == 0;
    uint32_t lv = 0;
    return s_exp && esp_io_expander_get_level(s_exp, PWR_EXIO, &lv) == ESP_OK && (lv & PWR_EXIO);
}

void buttons_init(void)
{
    gpio_config_t c = {
        .pin_bit_mask = 1ULL << BOOT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = 1,
    };
    gpio_config(&c);
    s_exp = bsp_io_expander_init();
    if (s_exp) esp_io_expander_set_dir(s_exp, PWR_EXIO, IO_EXPANDER_INPUT);
    else ESP_LOGW("buttons", "no TCA9554: the talk button will not work");
    for (int i = 0; i < BTN_COUNT; i++) s_btn[i].down = raw(i);
}

bool buttons_held(button_t b)
{
    return raw(b);
}

button_event_t buttons_poll(button_t b)
{
    bool r = raw(b);
    if (r == s_btn[b].down) {
        s_btn[b].count = 0;
        return BTN_NONE;
    }
    if (++s_btn[b].count < DEBOUNCE_TICKS) return BTN_NONE;
    s_btn[b].count = 0;
    s_btn[b].down = r;
    return r ? BTN_PRESSED : BTN_RELEASED;
}
