#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define FOLO_STORAGE_MOUNT_POINT "/storage"
#define FOLO_MAX_ELF_APPS        12

typedef struct {
    char name[32];     // Display name without ".elf"
    char path[64];     // Full VFS path, e.g. "/storage/m5code.elf"
    uint32_t size;     // File size in bytes
} folo_elf_entry_t;

esp_err_t svc_storage_init(void);
esp_err_t svc_storage_get_info(size_t *total_bytes, size_t *used_bytes);
int svc_storage_list_apps(folo_elf_entry_t *out, int max_count);
