#pragma once

#include "esp_err.h"
#include "host_api.h"

esp_err_t svc_settings_init(void);
const folo_settings_t *svc_settings_get(void);
folo_settings_t *svc_settings_mut(void);
esp_err_t svc_settings_save(void);

// Auto-sleep inactivity timer (tracks activity across Host OS and ELF apps)
void svc_sleep_timer_kick(void);
bool svc_sleep_timer_expired(void);
uint32_t svc_sleep_timer_remaining_sec(void);
