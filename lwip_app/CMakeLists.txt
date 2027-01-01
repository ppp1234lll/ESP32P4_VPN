idf_component_register(
    SRCS
                        "ping/lwip_ping.c"
                        "tcp_client/tcp_client.c"
                        "tcp_client/tunnel_diag.c"
                        "snmp_udp/snmp_udp.c"
                        "onvif/onvif.c"
                        "onvif/onvif_agree.c"
                        "onvif/onvif_deal.c"
                        "onvif/onvif_digest.c"
                        "onvif/onvif_prefixlen.c"
                        "onvif/onvif_tcp.c"
                        "port_scan/port_scan.c"
                        "udp_multicast/udp_multicast.c"
                        "rtsp_client/rtsp_task.c"
                        "web_server/local_web.c"
                        "web_server/web_api.c"
                        "web_server/web_param_api.c"
                        "web_server/web_json.c"
    INCLUDE_DIRS        "."
                        "ping"
                        "tcp_client"
                        "snmp_udp"
                        "onvif"
                        "port_scan"
                        "udp_multicast"
                        "rtsp_client"
                        "web_server"
                        "../main"
    REQUIRES            bsp drivers tasks freertos lwip nvs_flash app_update esp_app_format mbedtls
                        esp_timer esp_event esp_netif esp_eth esp_hw_support heap esp_http_server
                        spi_flash esp_driver_gpio esp_driver_uart fatfs vfs
    EMBED_FILES         "web_server/web/web_index.html"
                        "web_server/web/web_app.js"
                        "web_server/web/web_style.css")

# (END OF FILE)
