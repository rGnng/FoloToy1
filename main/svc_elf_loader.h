#pragma once

#include "esp_err.h"
#include "host_api.h"

/**
 * Read optional `.folo_meta` metadata section from a RISC-V ELF32 file
 * without loading the ELF into RAM. Returns true if valid FOLO metadata was found.
 */
bool svc_elf_read_meta(const char *path, folo_app_meta_t *out_meta);

/**
 * Load a RISC-V ELF32 PIE (.elf) file from VFS (e.g. "/storage/m5code.elf"),
 * relocate into ESP32-C3 DIRAM/IRAM0 mirror, execute `folo_app_main(host)`,
 * and free all ELF memory upon return.
 */
esp_err_t svc_elf_run_file(const char *path, const folo_host_api_t *host, int *out_ret);
