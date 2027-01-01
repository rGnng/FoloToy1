#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "host_api.h"

esp_err_t bsp_i2c_init(void);
i2c_master_bus_handle_t bsp_i2c_get_bus(void);
void bsp_i2c_deinit_for_sleep(void);

esp_err_t bsp_battery_init(void);
void bsp_battery_read(folo_battery_t *out);
void bsp_battery_sleep(void);
