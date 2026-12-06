idf_component_register(
    SRCS "display_touch/waveshare_rgb_lcd_port.c" "display_touch/board_pins.c" "display_touch/hmi_startup_trace.c"
         "storage/storage_port.c" "storage/storage_nvs.c"
         "time/time_port.c" "time/time_esp.c"
    INCLUDE_DIRS "display_touch" "storage" "time"
    REQUIRES esp_driver_gpio esp_driver_i2c esp_lcd lvgl__lvgl espressif__esp_lvgl_adapter espressif__esp_lcd_touch_gt911
    PRIV_REQUIRES nvs_flash esp_timer
)
