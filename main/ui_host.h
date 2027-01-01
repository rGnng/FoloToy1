#pragma once

#include <stdbool.h>
#include "host_api.h"

void ui_host_init(void);
void ui_host_handle_button(const folo_btn_evt_t *evt);
void ui_host_handle_remote(folo_remote_action_t act);
void ui_host_request_redraw(void);
void ui_host_refresh_apps(void);
void ui_host_announce_view(void);
void ui_host_announce_boot(void);
void ui_host_render_if_needed(void);
bool ui_host_sleep_requested(void);
void ui_host_clear_sleep_request(void);
const char *ui_host_launch_requested(void);
void ui_host_clear_launch_request(void);
