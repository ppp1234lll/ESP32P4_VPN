/*
*********************************************************************************************************
*    函 数 名: UDP 组播模块接口
*    功能说明: udp_multicast.h（参考 udp_multicast.c 的 ESP-IDF lwIP BSD socket 移植版）
*    形    参: V1.0
*    返 回 值: UDP 组播接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       从参考工程 lwip_app/udp_multicast 移植到 LWIP/udp_multicast
*********************************************************************************************************
*/
#ifndef __UDP_MULTICAST_H__
#define __UDP_MULTICAST_H__

#include <stdint.h>
#include "lwip_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UDP_MULTICAST_RX_LEN        (800)
#define UDP_MULTICAST_DATA          (0x8000)     /* 兼容保留宏 */
#define UDP_MULTICAST_PORT          (12360)

typedef struct
{
    uint8_t flag;
    char    ip[20];
} udp_multicast_t;

/* 组播接收回调（用于替代参考工程未移植的 print_stroage_queue_data 队列） */
typedef void (*udp_multicast_rx_cb_t)(const uint8_t *data, uint16_t len,
                                      const char *src_ip, uint16_t src_port);

unsigned char udp_multicast_init(void);
void udp_multicast_start_function(void);
void udp_multicast_stop_function(void);
void udp_multicast_delete(void);                 /* 在 eth 任务上下文同步删除已停止的组播任务 */
void udp_multicast_request_reset(void);          /* 请求重启 UDP 组播连接 */

int  udp_socket_send_api(int sockfd, char *data, int len, char *ip, int port);
void udp_multicast_send_buff(uint8_t *buff, uint16_t len);

uint8_t udp_multicast_get_status(void);          /* 返回 LWIP_UDP_NO_CONNECT/INIT/CONNECT */
uint8_t udp_multicast_is_running(void);          /* 后台任务是否存在 */
void udp_multicast_set_rx_callback(udp_multicast_rx_cb_t cb);
int  udp_multicast_get_last_packet(uint8_t *buf, uint16_t cap); /* 读取最近一包组播数据，无新数据返回 0，长度返回 >0 */

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
