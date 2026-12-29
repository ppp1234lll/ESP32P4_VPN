/*
*********************************************************************************************************
*    函 数 名: LWIP ICMP Ping 检测模块接口
*    功能说明: lwip_ping.h（基于 ESP-IDF esp_ping 的单次 Ping、主/备网关检测与远程指定 IP Ping）
*    形    参: V1.0
*    返 回 值: Ping 接口声明与 eth_ping_t 类型
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       从 tasks/Task/src/eth.c 拆出 Ping 检测实现与 sg_ping_info_t 数据
*********************************************************************************************************
*/
#ifndef __LWIP_PING_H__
#define __LWIP_PING_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ETH_REMOTE_PING_NUM    (4U)

typedef struct
{
    uint8_t  start;
    uint8_t  ip[4];
    uint8_t  status[ETH_REMOTE_PING_NUM];
    uint16_t times[ETH_REMOTE_PING_NUM];
} eth_ping_t;

extern eth_ping_t sg_ping_info_t;

/* 对指定 IPv4 地址（网络字节序）执行 1 次 ICMP Ping，成功返回 RTT(ms)，失败返回 -1 */
int  lwip_ping_once_ms(uint32_t ip_net_order, uint32_t timeout_ms);

/* 主/备 Ping 检测与远程 IP Ping（由 eth 任务周期调用） */
void    eth_ping_timer_function(void);
void    eth_ping_detection_function(void);
int8_t  eth_ping_remote_ip_function(void);

/* 远程 Ping 结果查询与参数设置接口 */
uint8_t eth_get_ping_status(void);
void    eth_set_ping_status(uint8_t data);
void    eth_set_ping_ip_address(uint8_t *ip);
void   *eth_get_ping_info(void);

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
