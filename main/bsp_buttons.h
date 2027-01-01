#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "host_api.h"

esp_err_t bsp_buttons_init(QueueHandle_t evt_queue);
bool bsp_buttons_prepare_deep_sleep(void);
int bsp_buttons_read_mv(void);
