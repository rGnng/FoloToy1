idf_component_register(
    SRCS
        "main.c"
        "bsp_i2c.c"
        "bsp_display.c"
        "bsp_audio.c"
        "bsp_buttons.c"
        "svc_settings.c"
        "svc_wifi.c"
        "svc_ble_hid.c"
        "svc_storage.c"
        "svc_elf_loader.c"
        "svc_app_runtime.c"
        "svc_tts.c"
        "svc_http.c"
        "folo_fonts.c"
        "ui_host.c"
    INCLUDE_DIRS "."
)

spiffs_create_partition_image(storage ../storage_img FLASH_IN_PROJECT)
