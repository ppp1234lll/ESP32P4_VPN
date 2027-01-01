/*
*********************************************************************************************************
*    模块名称: tunnel_diag.h
*    功能说明: 隧道分段测速接口，仅串口主动测试，不修改在线隧道参数
*    修改记录 :
*        V1.0    2027-01-01   --       采集 TCP 状态、4G Ping、独立上行和摄像机直读
*********************************************************************************************************
*/
#ifndef TUNNEL_DIAG_H
#define TUNNEL_DIAG_H

#include <stdint.h>

/* 在 socket 所属任务中采样，函数返回前保持 fd 有效。 */
typedef struct
{
    uint32_t valid;
    uint32_t cwnd;
    uint32_t window;
    uint32_t flight;
    uint32_t free_bytes;
    uint32_t retry;
    uint32_t rto_ms;
    uint32_t ack_seq;
} tunnel_tcp_info_t;

void tunnel_diag_tcp(int fd, tunnel_tcp_info_t *info);

/* 本机回环标记匹配和接收计数，仅在串口主动发起测试时启用。 */
uint8_t tunnel_diag_match(const uint8_t *data, uint16_t len, uint32_t *run);
void tunnel_diag_receive(uint8_t lane, uint32_t run, uint16_t len);

/* 串口命令入口，主动测试仅连接已配置目标。 */
int tunnel_diag_command(int argc, char **argv);

#endif
/******************************************  (END OF FILE) **********************************************/
