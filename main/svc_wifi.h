#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    bool enabled;
    bool connecting;
    bool connected;
    int8_t rssi;
    char ssid[33];
    char ip[16];
} folo_wifi_status_t;

typedef void (*svc_wifi_change_cb_t)(void);

esp_err_t svc_wifi_init(svc_wifi_change_cb_t on_change);
esp_err_t svc_wifi_set_enabled(bool enable);
esp_err_t svc_wifi_connect(const char *ssid, const char *pass);
void svc_wifi_get_status(folo_wifi_status_t *out);
bool svc_wifi_is_connected(void);
bool svc_wifi_suspend_for_app(void);
void svc_wifi_resume_from_app(void);
void svc_wifi_stop_for_sleep(void);
