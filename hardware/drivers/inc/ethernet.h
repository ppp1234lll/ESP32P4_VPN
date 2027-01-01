/*
*********************************************************************************************************
*    模块名称: IP101 / IP101GR 有线以太网
*    功能说明: ESP32-P4 内置 EMAC，RMII 外部 50 MHz 时钟，ESP-NETIF 和 lwIP
*    修改记录 :
*        V1.0    2026-12-21   --       增加初始化、IPv4 查询与网络测试接口
*        V1.1    2026-12-26   --       声明 ethernet_get_netif 与 ethernet_get_eth_handle 接口
*        V1.2    2026-12-28   --       删除 DHCP 自动获取，新增固定 IP 与 MAC 设置接口
*        V1.3    2026-12-31   --       新增 ethernet_get_mac 读取当前以太网 MAC（替代 tasks/port 的 lwip_get_mac_addr）
*********************************************************************************************************
*/
#ifndef DRIVERS_ETHERNET_H
#define DRIVERS_ETHERNET_H

#include <stdint.h>
#include "esp_err.h"
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t ethernet_init(void);                             // 启动网口并关闭 DHCP（固定 IP 模式），不等待插线
esp_err_t ethernet_set_static_ip(const uint8_t ip[4], const uint8_t netmask[4],
                                const uint8_t gateway[4], const uint8_t dns[4]); // 设置固定 IP/掩码/网关/DNS（自动确保 DHCP 停止）
esp_err_t ethernet_set_mac_address(const uint8_t mac[6]);  // 设置网口 MAC（同步写入 EMAC 硬件与 netif）
esp_err_t ethernet_get_ip(esp_netif_ip_info_t *info);      // 当前有线 IPv4，未就绪返回 ESP_ERR_INVALID_STATE
esp_err_t ethernet_get_mac(uint8_t mac[6]);                 // 读取当前以太网 MAC（驱动未就绪时回退 eFuse 出厂 MAC）
void ethernet_status(void);                               // 显示 MAC、链路、IP、掩码、网关与 DNS
void ethernet_test(void);                                 // 从有线网口向当前网关发送 3 次 Ping
esp_netif_t *ethernet_get_netif(void);                     // 获取有线网口 esp_netif 句柄（供静态IP/MAC配置与状态查询）
void *ethernet_get_eth_handle(void);                       // 获取 esp_eth_handle_t 句柄（供 MAC 地址读取）

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
