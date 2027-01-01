#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host_api.h"

esp_err_t bsp_buttons_init(QueueHandle_t evt_queue);
void bsp_buttons_set_notify_task(TaskHandle_t task);
void bsp_buttons_set_standby_mode(bool standby);
bool bsp_buttons_prepare_deep_sleep(void);
int bsp_buttons_read_mv(void);
