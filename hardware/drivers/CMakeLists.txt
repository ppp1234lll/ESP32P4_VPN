idf_component_register(SRCS "src/sdcard.c" "src/ml353.c" "src/ml353_rndis.c" "src/uvc.c" "src/gps.cpp" "src/ethernet.c"
                    INCLUDE_DIRS "inc"
                    REQUIRES esp_driver_gpio esp_driver_uart esp_timer usb usb_host_uvc iot_usbh_rndis iot_usbh_cdc iot_eth esp_psram espp__gps esp_netif esp_modem esp_common
                    PRIV_REQUIRES fatfs sdmmc esp_driver_sdmmc esp_hw_support esp_eth esp_event lwip)
