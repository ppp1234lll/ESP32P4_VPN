/*
*********************************************************************************************************
*    函 数 名: LWIP ICMP Ping 检测模块
*    功能说明: lwip_ping.c（从 tasks/Task/src/eth.c 拆出的 Ping 检测功能模块，基于 ESP-IDF esp_ping）
*    形    参: V1.0
*    返 回 值: 单次 Ping、主/备网络 Ping 状态检测、远程指定 IP Ping 与结果查询接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       从 eth.c 拆出全部 Ping 检测代码到 LWIP/ping，eth.c 仅保留任务调度
*********************************************************************************************************
*/
#include "main.h"
#include "lwip_ping.h"
#include "ping/ping_sock.h"
#include "lwip/ip4_addr.h"

eth_ping_t sg_ping_info_t = {0};

/*
*********************************************************************************************************
*    函 数 名: lwip_ping_link_up
*    功能说明: 判断以太网 netif 是否在线可用
*    形    参: 无
*    返 回 值: 1-在线 0-离线
*********************************************************************************************************
*/
static bool lwip_ping_link_up(void)
{
    esp_netif_t *nif = ethernet_get_netif();
    return (nif != NULL && esp_netif_is_netif_up(nif)) ? true : false;
}

/* ======================== Ping 检测（esp_ping） ======================== */

/*
*********************************************************************************************************
*    函 数 名: eth_ping_once_ms
*    功能说明: 对指定 IPv4 地址执行 1 次 ICMP Ping，返回 RTT(ms)，失败返回 -1
*********************************************************************************************************
*/
int lwip_ping_once_ms(uint32_t ip_net_order, uint32_t timeout_ms)
{
    esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
    config.count = 1;
    config.timeout_ms = timeout_ms;
    ip_addr_set_ip4_u32(&config.target_addr, ip_net_order);

    esp_netif_t *nif = ethernet_get_netif();
    if (nif != NULL) {
        int ifindex = esp_netif_get_netif_impl_index(nif);
        if (ifindex > 0) config.interface = (uint8_t)ifindex;
    }

    esp_ping_handle_t handle = NULL;
    if (esp_ping_new_session(&config, NULL, &handle) != ESP_OK || handle == NULL) return -1;
    if (esp_ping_start(handle) != ESP_OK) {
        esp_ping_delete_session(handle);
        return -1;
    }

    uint32_t req = 0, reply = 0, duration = 0;
    uint32_t waited = 0;
    while (waited < timeout_ms + 200U) {
        esp_ping_get_profile(handle, ESP_PING_PROF_REQUEST, &req, sizeof(req));
        esp_ping_get_profile(handle, ESP_PING_PROF_REPLY, &reply, sizeof(reply));
        if (reply > 0) break;
        vTaskDelay(pdMS_TO_TICKS(20));
        waited += 20;
    }
    esp_ping_get_profile(handle, ESP_PING_PROF_DURATION, &duration, sizeof(duration));
    (void)esp_ping_stop(handle);
    esp_ping_delete_session(handle);
    return (reply > 0) ? (int)((duration > 0) ? duration : 1U) : -1;
}

/*******************************************************************************************************
*    函 数 名: eth_ping_remote_ip_function
*    功能说明: eth_ping_remote_ip_function（业务接口实现）
*    形    参: 无
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t eth_ping_remote_ip_function(void)
{
    uint32_t ip_u32 = 0;

    if (!lwip_ping_link_up()) {
        sg_ping_info_t.start = 0;
        return -1;
    }
    if (sg_ping_info_t.start == 0) return 0;
    if (sg_ping_info_t.ip[0] == 0 && sg_ping_info_t.ip[1] == 0 &&
        sg_ping_info_t.ip[2] == 0 && sg_ping_info_t.ip[3] == 0) {
        sg_ping_info_t.start = 0;
        return 0;
    }

    memcpy(&ip_u32, sg_ping_info_t.ip, 4);
    for (uint8_t i = 0; i < ETH_REMOTE_PING_NUM; i++) {
        int rtt = lwip_ping_once_ms(ip_u32, 800);
        sg_ping_info_t.status[i] = (rtt >= 0) ? 1U : 0U;
        sg_ping_info_t.times[i] = (rtt >= 0) ? (uint16_t)rtt : 0U;
        wdt_feed();
    }
    sg_ping_info_t.start = 0;
    return 1;
}

/*******************************************************************************************************
*    函 数 名: eth_ping_timer_function
*    功能说明: eth_ping_timer_function（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void eth_ping_timer_function(void)
{
    /* 周期 Ping 调度由 eth_ping_detection_function 内部基于 HAL_GetTick 完成 */
}

/*******************************************************************************************************
*    函 数 名: eth_ping_detection_function
*    功能说明: eth_ping_detection_function（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void eth_ping_detection_function(void)
{
    static uint32_t last_ping_ms = 0;
    struct local_ip_t *local = (struct local_ip_t *)app_get_local_network_function();
    uint32_t interval = app_get_next_ping_time();

    if (interval < 5000U) interval = 5000U;
    if ((HAL_GetTick() - last_ping_ms) < interval) return;
    last_ping_ms = HAL_GetTick();

    if (local == NULL) return;
    if (!lwip_ping_link_up() || ethernet_get_netif() == NULL) {
        det_set_main_network_status(NET_STATUS_NO_IP);
        det_set_main_network_sub_status(NET_STATUS_NO_IP);
        return;
    }

    uint32_t ip0 = 0, ip1 = 0;
    memcpy(&ip0, local->ping_ip, 4);
    memcpy(&ip1, local->ping_sub_ip, 4);

    if (ip0 != 0) {
        int rtt = lwip_ping_once_ms(ip0, 800);
        det_set_main_network_status(rtt < 0 ? NET_STATUS_FAULT :
                                    (rtt > 500 ? NET_STATUS_DELAY : NET_STATUS_NORMAL));
    } else {
        det_set_main_network_status(NET_STATUS_NO_IP);
    }

    if (ip1 != 0) {
        int rtt = lwip_ping_once_ms(ip1, 800);
        det_set_main_network_sub_status(rtt < 0 ? NET_STATUS_FAULT :
                                        (rtt > 500 ? NET_STATUS_DELAY : NET_STATUS_NORMAL));
    } else {
        det_set_main_network_sub_status(NET_STATUS_NO_IP);
    }
}

/*******************************************************************************************************
*    函 数 名: eth_get_ping_status
*    功能说明: 获取远程 ping 检测状态
*    形    参: 无
*    返 回 值: sg_ping_info_t.start
*******************************************************************************************************/
uint8_t eth_get_ping_status(void)
{
    return sg_ping_info_t.start;
}

/*******************************************************************************************************
*    函 数 名: eth_set_ping_status
*    功能说明: 设置远程 ping 检测状态
*    形    参: data-启动标志
*    返 回 值: 无
*******************************************************************************************************/
void eth_set_ping_status(uint8_t data)
{
    sg_ping_info_t.start = data;
}

/*******************************************************************************************************
*    函 数 名: eth_set_ping_ip_address
*    功能说明: 设置远程 ping 目标 IP 地址
*    形    参: ip-4 字节 IP 数组
*    返 回 值: 无
*******************************************************************************************************/
void eth_set_ping_ip_address(uint8_t *ip)
{
    if (ip == NULL) return;
    memcpy(sg_ping_info_t.ip, ip, 4);
}

/*
*********************************************************************************************************
*    函 数 名: eth_get_ping_info
*    功能说明: 获取远程 ping 结果结构指针
*    形    参: 无
*    返 回 值: 指向 sg_ping_info_t 的指针
*********************************************************************************************************
*/
void *eth_get_ping_info(void)
{
    return &sg_ping_info_t;
}

/******************************************  (END OF FILE) **********************************************/
