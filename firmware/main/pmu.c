/*
 * Portions adapted from Meta's muse-gadget-sdk (esp32/components/muse/muse_pmu.c):
 *
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * Modified for this project: reduced to the AXP2101 setup the puck needs
 * (10 s power-key hold-off, battery reading, talk-safe key shutdown).
 */
#include "esp_check.h"
#include "esp_log.h"
#include "pmu.h"

static const char *TAG = "pmu";

#define AXP2101_ADDR 0x34
#define REG_STATUS1 0x00      /* bit5 VBUS good, bit3 battery present */
#define REG_STATUS2 0x01      /* bits[6:5] 01 = charging */
#define REG_COMMON_CFG 0x10   /* bit2 = shut down after 16 s of PWR; bits 1:0 are self-clearing commands */
#define REG_GAUGE_CTRL 0x18   /* bit3 = fuel gauge */
#define REG_PWROFF_EN 0x22    /* bit1 = power off when PWR is held past the hold-off */
#define REG_IRQ_LEVEL 0x27    /* bits[3:2] power-key hold-to-off time */
#define REG_ADC_ENABLE 0x30   /* bit0 = battery voltage */
#define REG_BAT_DETECT 0x68   /* bit0 = battery detection */
#define REG_BAT_PERCENT 0xA4
#define PKEY_OFF_10S (3u << 2)
#define PKEY_ON_1S 2u         /* bits[1:0]: hold-to-on time */
#define PWROFF_KEY (1u << 1)
#define CFG_PWRON_16S (1u << 2)
#define CFG_COMMANDS 0x03u
#define CFG_POWER_OFF 0x01u

static i2c_master_dev_handle_t s_dev;
static bool s_16s_cleared;

static esp_err_t rd(uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, val, 1, 50);
}

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), 50);
}

esp_err_t pmu_init(i2c_master_bus_handle_t bus)
{
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = AXP2101_ADDR,
        .scl_speed_hz = 400000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &cfg, &s_dev), TAG, "add device");
    uint8_t v;
    ESP_RETURN_ON_ERROR(rd(REG_IRQ_LEVEL, &v), TAG, "AXP2101 not responding");
    ESP_RETURN_ON_ERROR(wr(REG_IRQ_LEVEL, (v & ~0x0F) | PKEY_OFF_10S | PKEY_ON_1S), TAG, "set key times");
    /* Earlier firmware can leave these off; the battery reading needs them. */
    static const struct { uint8_t reg, bit; } need[] = {
        {REG_BAT_DETECT, 0x01}, {REG_ADC_ENABLE, 0x01}, {REG_GAUGE_CTRL, 0x08}};
    for (size_t i = 0; i < sizeof(need) / sizeof(need[0]); i++) {
        if (rd(need[i].reg, &v) == ESP_OK && !(v & need[i].bit)) wr(need[i].reg, v | need[i].bit);
    }
    ESP_LOGI(TAG, "AXP2101 ready");
    return ESP_OK;
}

esp_err_t pmu_set_key_shutdown(bool on)
{
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    uint8_t v = 0;
    esp_err_t err = rd(REG_PWROFF_EN, &v);
    if (err == ESP_OK) err = wr(REG_PWROFF_EN, on ? v | PWROFF_KEY : v & ~PWROFF_KEY);
    esp_err_t err16 = ESP_OK;
    if (on == s_16s_cleared) {
        err16 = rd(REG_COMMON_CFG, &v);
        v &= ~CFG_COMMANDS; /* never write a 1 to the command bits */
        if (err16 == ESP_OK && on) {
            err16 = wr(REG_COMMON_CFG, v | CFG_PWRON_16S);
            s_16s_cleared = err16 != ESP_OK;
        } else if (err16 == ESP_OK && (v & CFG_PWRON_16S)) {
            err16 = wr(REG_COMMON_CFG, v & ~CFG_PWRON_16S);
            s_16s_cleared = err16 == ESP_OK;
        }
    }
    return err != ESP_OK ? err : err16;
}

esp_err_t pmu_power_off(void)
{
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    uint8_t v = 0;
    ESP_RETURN_ON_ERROR(rd(REG_COMMON_CFG, &v), TAG, "read");
    return wr(REG_COMMON_CFG, (v & ~CFG_COMMANDS) | CFG_POWER_OFF);
}

int pmu_battery_percent(void)
{
    uint8_t st, pct;
    if (!s_dev || rd(REG_STATUS1, &st) != ESP_OK || !(st & 0x08)) return -1;
    return rd(REG_BAT_PERCENT, &pct) == ESP_OK ? pct : -1;
}

void pmu_log(void)
{
    uint8_t s1 = 0, s2 = 0, hi = 0, lo = 0, pct = 0, det = 0, chg = 0;
    if (!s_dev) return;
    rd(REG_STATUS1, &s1); rd(REG_STATUS2, &s2); rd(REG_BAT_DETECT, &det); rd(REG_BAT_PERCENT, &pct);
    rd(0x34, &hi); rd(0x35, &lo); /* battery voltage, mV */
    rd(0x18, &chg);               /* bit1 = charger on */
    ESP_LOGI(TAG, "USB %s, battery %s, %d mV, %d%%, charge state %d (raw %02x %02x det %02x en %02x)",
             s1 & 0x20 ? "yes" : "no", s1 & 0x08 ? "found" : "NOT found", (hi & 0x3F) << 8 | lo, pct, s2 & 7,
             s1, s2, det, chg);
}

bool pmu_charging(void)
{
    uint8_t st;
    return s_dev && rd(REG_STATUS2, &st) == ESP_OK && ((st >> 5) & 3) == 1;
}
