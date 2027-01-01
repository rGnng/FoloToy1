#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "host_api.h"

#define FOLO_BLE_MAX_SCAN_DEVS 6

typedef struct {
    uint8_t bda[6];
    uint8_t addr_type;
    int8_t rssi;
    uint16_t appearance;
    char name[32];
} folo_ble_dev_t;

typedef struct {
    bool enabled;
    bool scanning;
    bool connecting;
    bool connected;
    int bond_count;
    int remote_battery; // -1 if unknown
    char peer_name[32];
    char last_key[28];
    int scan_count;
    folo_ble_dev_t devs[FOLO_BLE_MAX_SCAN_DEVS];
} folo_ble_status_t;

typedef void (*svc_ble_change_cb_t)(void);
typedef void (*svc_ble_action_cb_t)(folo_remote_action_t action, const char *label);

esp_err_t svc_ble_hid_init(svc_ble_change_cb_t on_change, svc_ble_action_cb_t on_action);
esp_err_t svc_ble_hid_set_enabled(bool enable);
esp_err_t svc_ble_hid_scan_start(void);
esp_err_t svc_ble_hid_connect_index(int idx);
esp_err_t svc_ble_hid_connect_saved(void);
esp_err_t svc_ble_hid_disconnect(void);
esp_err_t svc_ble_hid_clear_bonds(void);
void svc_ble_hid_get_status(folo_ble_status_t *out);
bool svc_ble_hid_is_connected(void);
void svc_ble_hid_stop_for_sleep(void);
