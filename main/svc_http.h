#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*svc_http_launch_cb_t)(const char *elf_path);

void svc_http_set_launch_cb(svc_http_launch_cb_t cb);
esp_err_t svc_http_start(void);
void svc_http_stop(void);
bool svc_http_is_running(void);

#ifdef __cplusplus
}
#endif
