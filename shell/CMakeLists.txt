idf_component_register(SRCS "src/shell.c"
                    INCLUDE_DIRS "inc"
                    REQUIRES console bsp drivers tasks lwip_app esp_common esp_system app_update)

# (END OF FILE)
