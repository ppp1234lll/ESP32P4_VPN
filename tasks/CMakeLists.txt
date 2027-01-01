idf_component_register(
    SRCS
                        "Task/src/alarm.c"
                        "Task/src/app.c"
                        "Task/src/cam_tunnel.c"
                        "Task/src/camera_photo.c"
                        "Task/src/det.c"
                        "Task/src/dtu.c"
                        "Task/src/eth.c"
                        "Task/src/gsm.c"
                        "Task/src/gsm_flow.c"
                        "Task/src/send.c"
                        "Update/src/update.c"
                        "Update/src/update_http.c"
                        "Upload/src/upload.c"
                        "Upload/src/upload_http.c"
                        "User/src/com.c"
                        "User/src/ctrl_board.c"
                        "User/src/error.c"
                        "User/src/log.c"
                        "User/src/save.c"
                        "User/src/start.c"
                        "tool/src/convert.c"
                        "tool/src/crc.c"
                        "tool/src/http_client.c"
                        "tool/src/tun_deflate.c"
    INCLUDE_DIRS
        "${CMAKE_CURRENT_LIST_DIR}/../main"
        "${CMAKE_CURRENT_LIST_DIR}/../shell/inc"
        "Task/inc"
        "Update/inc"
        "Upload/inc"
        "User/inc"
        "tool/inc"
    REQUIRES bsp drivers lwip_app freertos lwip nvs_flash app_update fatfs
             esp_timer esp_event esp_netif esp_eth esp_http_client mbedtls cjson
             spi_flash esp_driver_gpio esp_driver_uart esp_hw_support heap)

# (END OF FILE)
