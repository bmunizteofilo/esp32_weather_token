idf_component_register(SRCS "main.c" "st7796.c" "ft6336u.c" "lvgl_app.c" "dashboard_service.c"
                       REQUIRES esp_lcd lvgl esp_timer esp_driver_i2c nvs_flash esp_wifi esp_netif esp_event esp_http_client esp_http_server json mbedtls
                       INCLUDE_DIRS ".")
