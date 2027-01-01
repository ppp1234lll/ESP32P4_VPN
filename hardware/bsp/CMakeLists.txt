idf_component_register(SRCS "src/bsp_led.c" "src/bsp_elock.c" "src/bsp_key.c" "src/bsp_rs485.c"
                         "src/bsp_timer.c" "src/bsp_wdt.c" "src/bsp_rtc.c" "src/bsp_uart2.c"
                         "src/bsp_chip_info.c"
                    INCLUDE_DIRS "inc"
                    REQUIRES esp_driver_gpio esp_timer esp_driver_uart button spi_flash esp_psram esp_app_format esp_common
                    PRIV_REQUIRES esp_driver_gptimer)
