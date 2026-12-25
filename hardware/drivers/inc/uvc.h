/*
*********************************************************************************************************
*    函 数 名: USB 摄像头驱动模块
*    功能说明: uvc.h
*    形    参: V1.0
*    返 回 值: 头文件
*    说    明: 基于 ESP Component Registry 官方组件 espressif/usb_host_uvc 实现（UVC 协议 USB 摄像头）
*              需要在 menuconfig 中开启 PSRAM（帧缓冲存放在 PSRAM 中）
*********************************************************************************************************
*/
#ifndef _UVC_H_
#define _UVC_H_

#include <stdint.h>

#define UVC_H_RES               640                                     // 图像宽度
#define UVC_V_RES               480                                     // 图像高度
#define UVC_FPS                 15                                      // 帧率
#define UVC_FRAME_FORMAT        UVC_VS_FORMAT_MJPEG                     // 图像格式：MJPEG
#define UVC_OPEN_TIMEOUT_MS     (5000)                                  // 打开摄像头超时时间 ms
#define UVC_FRAME_TIMEOUT_MS    (5000)                                  // 等待一帧数据的超时时间 ms
#define UVC_PRINT_EVERY_N       30                                      // 每 N 帧打印一次统计信息

/* 供外部调用的函数声明 */
void uvc_init(void);                                                 // USB 摄像头初始化
void uvc_test(void);                                                 // USB 摄像头测试（读取并打印摄像头参数）

#endif
/******************************************  (END OF FILE) **********************************************/
