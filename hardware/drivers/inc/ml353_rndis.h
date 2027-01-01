/*
*********************************************************************************************************
*    模块名称: ML353 4G 模组 USB RNDIS 网卡驱动（espressif/iot_usbh_rndis 官方组件版）
*    功能说明: 基于官方组件 iot_usbh_rndis + iot_usbh_cdc + iot_eth 实现 USB Host RNDIS 协议栈，
*              将模组 USB 网卡封装为标准 esp_netif（DHCP Client），向 lwIP socket 提供数据通道。
*              硬件通道：ESP32-P4 USB-OTG1（全速控制器，内部 FS PHY，DM=GPIO26 / DP=GPIO27，原理图 USBFS_N/USBFS_P）。
*              与 UVC 摄像头（OTG0 高速口）共享同一 USB Host 库（peripheral_map = BIT0|BIT1）与唯一事件任务。
*              AT 控制仍走 UART4（ml353.c），UART 不进入 PPP 数据模式。
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-30   --       新建文件：USB FS RNDIS 网卡初始化、DHCP IP 状态缓存与网卡名导出
*        V1.1    2026-12-30   --       新增 ml353_rndis_kick_dhcp()（拨号后重启 DHCP 立即发起 Discover）与
*                                      RNDIS 网卡 TX/RX/ARP/DHCP 计数统计（定位 DHCP 不通根因）
*        V1.2    2026-12-30   --       修正主机 MAC 取 OID_802_3_PERMANENT_ADDRESS（原组件误用模组口 CURRENT_ADDRESS）
*        V1.3    2026-12-30   --       配合 CDC 通知关闭与 workmode=1 实板调通 DHCP 及平台 TCP，清理临时诊断代码
*        V1.4    2026-12-31   --       提供网卡提交字节、发送耗时与失败次数快照
*        V1.5    2027-01-01   --       新增 ml353_rndis_reset_lease()：切换 SIM 卡后清除 RNDIS 网卡 DHCP 租约与
*                                      缓存 IP，使下次 ml353_rndis_connect() 重新拨号并获取新卡 IP
*********************************************************************************************************
*/
#ifndef __ML353_RNDIS_H
#define __ML353_RNDIS_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ML353_RNDIS_IF_KEY     "4G_RNDIS"    /* esp_netif if_key，须与有线 ETH_DEF / PPP_DEF 不重复 */
#define ML353_RNDIS_IF_DESC    "rndis"       /* esp_netif if_desc */

/* 初始化 USB Host 双端口、CDC 驱动（skip_init_usb_host_driver）、RNDIS 驱动与 RNDIS esp_netif（幂等） */
esp_err_t ml353_rndis_init(void);
/* 等待 RNDIS 网卡通过 DHCP 获取到非 0 IPv4 地址；成功 ESP_OK，超时 ESP_ERR_TIMEOUT */
esp_err_t ml353_rndis_wait_ip(uint32_t timeout_ms);
/* 重启 RNDIS 网卡 DHCP 客户端（先 stop 再 start，立即发起 DHCP Discover），用于模组拨号成功后触发 DHCP */
esp_err_t ml353_rndis_kick_dhcp(void);
/* 切换 SIM 卡后清除 RNDIS 网卡 DHCP 租约与缓存 IP，使下次 ml353_rndis_connect() 重新拨号并获取新卡 IP */
esp_err_t ml353_rndis_reset_lease(void);
/* RNDIS 网卡是否已获取有效 IPv4 地址 */
bool ml353_rndis_is_up(void);
/* RNDIS USB 数据链路是否处于连接状态（media connect / USB CDC port 已就绪） */
bool ml353_rndis_is_link_up(void);
/* RNDIS 网卡分配的 IPv4 地址字符串（未在线返回 "--"） */
const char *ml353_rndis_get_ip(void);
/* RNDIS 网卡 lwIP 接口名（如 "en2"，供 SO_BINDTODEVICE 使用；未在线返回 NULL） */
const char *ml353_rndis_get_ifname(void);
/* 获取 RNDIS 的 esp_netif 句柄（供查询网关/DNS 等；未初始化返回 NULL） */
esp_netif_t *ml353_rndis_get_netif(void);
/* 获取 RNDIS 网卡 MAC 字符串（未获取到时返回 "--"） */
void ml353_rndis_get_mac_str(char *out, size_t out_size);

/* 全网卡累计计数（含其他业务），采样端按无符号差值处理回绕 */
typedef struct
{
    uint32_t bytes;
    uint32_t submit_us;
    uint32_t errors;
} ml353_rndis_tx_stat_t;

/* 读取 RNDIS 驱动提交统计，耗时包含等待上一个 OUT 传输释放的时间 */
ml353_rndis_tx_stat_t ml353_rndis_get_tx_stat(void);

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
