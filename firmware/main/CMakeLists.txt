idf_component_register(SRCS "main.c"
                            "app_state.c" "settings.c" "history.c"
                            "sensors.c" "leds.c"
                            "display.c" "ui.c" "ui_screens.c" "epd_partial_test.c"
                            "net.c" "online.c" "web.c"
                            "sun.c" "tz_db.c"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES epd_2in9_bwr gfx sensirion
                                     esp_driver_i2c esp_driver_spi esp_driver_gpio esp_driver_rmt esp_timer
                                     esp_wifi esp_netif esp_event nvs_flash lwip esp_app_format
                                     esp_http_client mbedtls esp_http_server
                       EMBED_TXTFILES "web/index.html" "web/config.html" "web/app.css" "web/app.js")
