/*
*********************************************************************************************************
*    函 数 名: ONVIF TCP HTTP 客户端接口
*    功能说明: onvif_tcp.h（ONVIF TCP 查询后台任务与连接接口）
*    形    参: V1.0
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植参考 onvif_tcp.h：去除 lwip raw tcp/memp/lwip_comm.h 依赖与重复 Ascii2Hex 声明
*********************************************************************************************************
*/
#ifndef __ONVIF_TCP_H
#define __ONVIF_TCP_H

#include <stdint.h>
#include "onvif.h"
#include "onvif_deal.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ONVIF_SUCCESS       0x00
#define DEVICE_ERROR        0x01
#define NETWORK_ERROR       0x02
#define GATEWAY_ERROR       0x04
#define OSD_ERROR           0x08
#define GET_TIME_ERROR      0x10
#define REBOOT_ERROR        0x20
#define SET_TIME_ERROR      0x40
#define TOKEN_ERROR         0x80

#define READ_DEVICE_INFO    1
#define IPC_REBOOT          2
#define IPC_TIME_SYNC       3
#define ERROR_MAX_NUM       3

typedef enum
{
    ONVIF_DEVICE = 0,
    ONVIF_NETWORK = 1,
    ONVIF_GATEWAY = 2,
    ONVIF_OSD = 3,
    ONVIF_TIMEGET = 4,
    ONVIF_REBOOT = 5,
    ONVIF_TIMESET = 6,
    ONVIF_TOKEN = 7,
} ONVIF_ID_T;

typedef struct
{
    uint8_t error_flag;
    uint8_t error_count[8];
    int8_t status;
} ipc_flag_t;

typedef struct
{
    uint8_t cmd;
    uint8_t tcp_status;
    int8_t status;          /* 1-查询中 2-查询完成（供 eth 状态机判断结束） */
} onvif_tcp_t;

extern onvif_tcp_t sg_onvif_tcp;

unsigned char onvif_tcp_client_init(void);
void onvif_tcp_client_start(void);          /* 启动一次 ONVIF TCP OSD 查询（置状态并创建任务） */
void onvif_tcp_client_stop(void);
void onvif_tcp_delete(void);                /* 在 eth 任务上下文同步回收已停止的 ONVIF TCP 任务 */
void onvif_tcp_request_reset(void);
uint8_t onvif_tcp_get_state(void);
uint8_t onvif_tcp_is_running(void);

int     onvif_tcp_link_carema(int sockt, char *ip, int port);
int     tcp_http_test(int sockfd);
void    onvif_get_ipc_ip_str(char *buff);
void    set_ipc_device_cmd(uint8_t cmd);
void    set_ipc_read_status(uint8_t dat);
int8_t  get_ipc_read_status(void);
int8_t  onvif_tcp_get_ipc_read_status(void);
int     onvif_get_ipc_port_str(void);
uint8_t onvif_get_ipc_net_status(void);
void    onvif_get_ipc_info_end(void);
void    onvif_set_ipc_info_start(void);
void    onvif_tcp_suspend(void);
void    onvif_tcp_resum(void);
int     connectTimeOut(int sock_t, struct sockaddr *sock_addr, int timeout);

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
