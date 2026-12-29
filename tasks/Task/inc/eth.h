/*
*********************************************************************************************************
*    函 数 名: 有线以太网任务接口声明
*    功能说明: eth.h（eth 任务调度接口；具体 Ping/TCP 收发/ONVIF/SNMP 功能已归入 LWIP 组件各功能子目录）
*    形    参: V1.1
*    返 回 值: 有线以太网任务与状态接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-26   --       有线以太网平台连接任务与状态接口声明
*        V1.1    2026-12-28   --       eth_ping_t/ETH_REMOTE_PING_NUM/Ping 与 TCP 接口声明拆至 LWIP 组件头文件，
*                                     此处包含 lwip_ping.h 并保留原接口声明保证外部调用点不变
*        V1.2    2026-12-28   --       新增 eth_apply_static_ip_function 固定 IP/MAC 下发接口（删除 DHCP）
*********************************************************************************************************
*/
#ifndef _ETH_H_
#define _ETH_H_

#include <stdint.h>
#include "lwip_ping.h"

// 摄像机检测方式
typedef enum
{
    IPC_PING = 1,
    IPC_PORT_SACN,
    ETH_RTSP,
} ipc_det_type_t;

// ONVIF 状态
typedef enum
{
    ETH_ONVIF_INIT = 0,
    ETH_ONVIF_START,
    ETH_ONVIF_OSD,
    ETH_ONVIF_END,
} eth_onvif_flag_t;

/* 函数声明（Ping 相关实现见 LWIP/ping/lwip_ping.c，TCP 相关实现见 LWIP/tcp_client/tcp_client.c） */
void tcp_set_send_buff(uint8_t *data, uint16_t len);
const char *eth_get_local_ip_str(void);

void eth_task_function(void);                    /* 以太网任务主循环（仅做任务调度） */
void eth_network_reset_function(void);           /* 网络复位处理 */
void eth_apply_static_ip_function(void);         /* 从参数区读取固定 IP/掩码/网关/DNS/MAC 并应用到网口 */
void eth_ping_timer_function(void);              /* ping 定时计数处理 */
void eth_ping_detection_function(void);          /* 本地网络 ping 检测处理 */
void eth_tcp_connect_control_function(void);     /* TCP 连接控制 */
int8_t eth_carema_search_function(void);         /* ONVIF 摄像机搜索、OSD 查询状态机 */
int8_t eth_ping_remote_ip_function(void);        /* 远程指定 IP ping 检测 */
void eth_set_tcp_cmd(uint8_t cmd);               /* 有线网络 TCP 通信使能 */
void eth_set_tcp_connect_reset(void);            /* 重启 TCP 连接 */
void eth_set_network_reset(void);                /* 触发协议栈重启 */
void eth_set_network_hw_reset(void);             /* 触发ETH硬件重启 */
void eth_set_udp_multicast_reset(void);          /* 触发UDP组播任务重启 */
uint8_t eth_get_network_cable_status(void);      /* 获取网线连接状态 */
uint8_t eth_get_tcp_status(void);                /* 获取 TCP 连接状态 */
uint8_t eth_get_udp_status(void);                /* 获取 UDP 组播连接状态 */
void eth_set_onvif_flag(uint8_t data);           /* 设置 ONVIF 状态 */
uint8_t eth_get_onvif_flag(void);                /* 获取 ONVIF 状态 */
void eth_set_snmp_flag(uint8_t data);            /* 设置 SNMP 查询请求标志 */
uint8_t eth_get_snmp_flag(void);                 /* 获取 SNMP 查询请求标志 */
void eth_save_ipc_info(char *ip, uint8_t id);    /* 保存摄像机设备信息 */
uint8_t eth_get_ping_status(void);               /* 获取远程 ping 检测状态 */
void eth_set_ping_status(uint8_t data);          /* 设置远程 ping 检测状态 */
void eth_set_ping_ip_address(uint8_t *ip);       /* 设置远程 ping 目标 IP 地址 */
void *eth_get_ping_info(void);                   /* 获取远程 ping 结果信息 */

#endif
/******************************************  (END OF FILE) **********************************************/
