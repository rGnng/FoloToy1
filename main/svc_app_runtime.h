#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_err.h"
#include "host_api.h"

typedef void (*folo_global_remote_cb_t)(folo_remote_action_t act);
typedef void (*folo_sleep_cb_t)(void);

void svc_app_runtime_init(QueueHandle_t btn_q, QueueHandle_t rem_q,
                          folo_global_remote_cb_t global_rem_cb,
                          folo_sleep_cb_t sleep_cb);

/**
 * Launch an ELF app from `/storage/...`:
 * - Creates a dedicated LVGL screen for the app
 * - Loads, relocates, runs `folo_app_main(host)`
 * - Cleans up the app screen & restores Host OS screen on exit
 */
esp_err_t svc_app_launch(const char *elf_path);
