/*
*********************************************************************************************************
*    函 数 名: RTSP 摄像机检测任务接口
*    功能说明: rtsp_task.h（参考 rtsp_client/rtsp_task.c 的 ESP-IDF BSD socket 移植版，RTSP OPTIONS 探测）
*    形    参: V1.0
*    返 回 值: RTSP 检测接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       从参考工程 lwip_app/rtsp_client/rtsp_task.c 移植到 LWIP/rtsp_client
*********************************************************************************************************
*/
#ifndef __RTSP_TASK_H__
#define __RTSP_TASK_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void    rtsp_timer_function(void);
int8_t  rtsp_get_ip_function(uint8_t ip[4]);
int8_t  rtsp_connect_server(uint8_t ip[4], int port);
int     rtsp_send_method(uint8_t ip[4]);
int     rtsp_recv_method(void);
int     rtsp_deal_recv_data(char *data);

void    rtsp_thread_start(void);
void    rtsp_thread_stop(void);
void    rtsp_delete(void);                     /* 在 eth 任务上下文同步回收已停止的 RTSP 任务 */
uint8_t rtsp_thread_is_running(void);

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
