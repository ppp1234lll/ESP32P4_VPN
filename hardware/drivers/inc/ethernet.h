/*
*********************************************************************************************************
*    模块名称: IP101 / IP101GR 有线以太网
*    功能说明: ESP32-P4 内置 EMAC，RMII 外部 50 MHz 时钟，ESP-NETIF 和 lwIP
*    修改记录 :
*        V1.0    2026-12-21   --       增加初始化、IPv4 查询与网络测试接口
*********************************************************************************************************
*/
#ifndef DRIVERS_ETHERNET_H
#define DRIVERS_ETHERNET_H

#include "esp_err.h"
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t ethernet_init(void);                             // 启动网口，不等待插线和 DHCP
esp_err_t ethernet_get_ip(esp_netif_ip_info_t *info);      // 当前有线 IPv4，未就绪返回 ESP_ERR_INVALID_STATE
void ethernet_status(void);                               // 显示 MAC、链路、IP、掩码、网关与 DNS
void ethernet_test(void);                                 // 从有线网口向当前网关发送 3 次 Ping

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
