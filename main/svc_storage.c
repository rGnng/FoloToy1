#include "svc_storage.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_spiffs.h"

static const char *TAG = "svc_storage";
static bool s_mounted = false;

esp_err_t svc_storage_init(void)
{
    if (s_mounted) return ESP_OK;

    esp_vfs_spiffs_conf_t conf = {
        .base_path = FOLO_STORAGE_MOUNT_POINT,
        .partition_label = "storage",
        .max_files = 4,
        .format_if_mount_failed = true,
    };
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SPIFFS mount failed: %s", esp_err_to_name(err));
        return err;
    }

    size_t total = 0, used = 0;
    esp_spiffs_info("storage", &total, &used);
    ESP_LOGI(TAG, "Mounted %s (used=%u / total=%u B)",
             FOLO_STORAGE_MOUNT_POINT, (unsigned)used, (unsigned)total);
    s_mounted = true;
    return ESP_OK;
}

esp_err_t svc_storage_get_info(size_t *total_bytes, size_t *used_bytes)
{
    if (!s_mounted) return ESP_ERR_INVALID_STATE;
    return esp_spiffs_info("storage", total_bytes, used_bytes);
}

static bool has_elf_ext(const char *name)
{
    size_t len = strlen(name);
    return len > 4 && strcmp(name + len - 4, ".elf") == 0;
}

int svc_storage_list_apps(folo_elf_entry_t *out, int max_count)
{
    if (!s_mounted || !out || max_count <= 0) return 0;

    DIR *dir = opendir(FOLO_STORAGE_MOUNT_POINT);
    if (!dir) return 0;

    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && count < max_count) {
        if (!has_elf_ext(ent->d_name)) continue;

        folo_elf_entry_t *item = &out[count];
        memset(item, 0, sizeof(*item));

        snprintf(item->path, sizeof(item->path), "%s/%.50s", FOLO_STORAGE_MOUNT_POINT, ent->d_name);

        size_t base_len = strlen(ent->d_name) - 4;
        if (base_len >= sizeof(item->name)) base_len = sizeof(item->name) - 1;
        memcpy(item->name, ent->d_name, base_len);
        item->name[base_len] = '\0';

        struct stat st;
        if (stat(item->path, &st) == 0) {
            item->size = (uint32_t)st.st_size;
        }
        count++;
    }
    closedir(dir);

    // Simple alphabetical sort for deterministic UI order
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            if (strcmp(out[i].name, out[j].name) > 0) {
                folo_elf_entry_t tmp = out[i];
                out[i] = out[j];
                out[j] = tmp;
            }
        }
    }
    return count;
}
