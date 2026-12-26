#pragma once
#include <stdbool.h>
#include "driver/i2c_master.h"

esp_err_t pmu_init(i2c_master_bus_handle_t bus);
/* off while talking: a long talk must not power the puck off */
esp_err_t pmu_set_key_shutdown(bool on);
esp_err_t pmu_power_off(void); /* everything goes off; holding PWR for 1 s, or plugging in USB, starts it again */
int pmu_battery_percent(void); /* -1 if no battery */
bool pmu_charging(void);
void pmu_log(void); /* one line with everything the power chip says about the battery */
