idf_component_register(SRCS "src/bsp_led.c" "src/bsp_elock.c" "src/bsp_key.c"
                    INCLUDE_DIRS "inc"
                    REQUIRES esp_driver_gpio esp_timer button)
