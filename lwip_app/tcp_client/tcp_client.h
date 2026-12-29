/*
*********************************************************************************************************
*    函 数 名: LWIP TCP 客户端模块接口
*    功能说明: tcp_client.h（有线平台 TCP 非阻塞连接状态机、数据收发与 socket 复位，替代 netconn 模型）
*    形    参: V1.0
*    返 回 值: TCP 客户端接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       从 tasks/Task/src/eth.c 拆出平台 TCP socket 管理到 LWIP/tcp_client
*********************************************************************************************************
*/
#ifndef __TCP_CLIENT_H__
#define __TCP_CLIENT_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* TCP 状态轮询（enable 非 0 允许通信，0 关闭连接）；内部完成 connect、recv 喂 com_rx_feed */
void        tcp_client_poll(uint8_t enable);
/* 关闭当前平台 TCP 与连接中的 socket（线程安全） */
void        tcp_client_close(void);
/* 更新物理链路状态（由 eth 任务根据插拔事件同步） */
void        tcp_client_set_link_state(uint8_t up);
/* 安排延时重连（delay_ms 毫秒后允许发起下一次 connect） */
void        tcp_client_request_reconnect(uint32_t delay_ms);
/* 当前平台 TCP 连接状态（LWIP_TCP_NO_CONNECT/INIT/CONNECT） */
uint8_t     tcp_client_get_status(void);
/* 本地有线 IP 字符串 */
const char *tcp_client_get_local_ip_str(void);

/* 兼容原有业务接口（签名保持不变，供 send.c/com.c/shell.c/local_web.c 调用） */
void        tcp_set_send_buff(uint8_t *data, uint16_t len);
uint8_t     eth_get_tcp_status(void);
const char *eth_get_local_ip_str(void);

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
