/*
*********************************************************************************************************
*    函 数 名: USB 摄像头驱动模块
*    功能说明: uvc.h
*    形    参: V1.2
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

/* ------------------------- 拍照与 SD 卡存储接口（供 Web“拍照测试”调用） ------------------------- */
uint8_t  uvc_photo_is_camera_ready(void);   // USB 摄像头是否已连接取流（1=已连接 0=未连接）
int      uvc_photo_capture(void);            // 抓一帧 MJPEG 校验 SOI/EOI 后存 /sdcard/*.jpg；0成功 1无摄像头 2超时 3非JPEG 5SD未挂载 6写文件失败
const char *uvc_photo_get_state(void);       // 状态字符串（READY / NONE / 具体原因）
uint32_t uvc_photo_get_size(void);           // 最近一次照片字节数
const char *uvc_photo_get_path(void);        // 最近一次照片完整路径
uint32_t uvc_photo_copy_jpeg(uint8_t *dst, uint32_t dst_cap); // 拷贝最近照片 JPEG 数据到 dst（配合互斥锁），返回字节数

#endif
/******************************************  (END OF FILE) **********************************************/
