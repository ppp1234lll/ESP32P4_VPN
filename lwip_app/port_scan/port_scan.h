/*
*********************************************************************************************************
*    函 数 名: 摄像机常用端口扫描模块接口
*    功能说明: port_scan.h（参考 port_scan.c 的 ESP-IDF lwIP BSD socket 移植版）
*    形    参: V1.0
*    返 回 值: 端口扫描接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       从参考工程 lwip_app/port_scan 移植到 LWIP/port_scan
*********************************************************************************************************
*/
#ifndef __PORT_SCAN_H__
#define __PORT_SCAN_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void  port_scan_timer_function(void);
void  port_scan_reset_state(void);
void  port_scan_detection_function(void);
int8_t port_scan_start(uint8_t ip[4], int port);

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
