/*
*********************************************************************************************************
*    函 数 名: USB 摄像头抓拍与平台上传模块接口声明
*    功能说明: camera_photo.h（对应参考工程 door_photo.h，适配本工程 USB UVC 摄像头）
*    形    参: V1.0
*    返 回 值: USB 摄像头抓拍存 SD 卡并上传平台的任务与状态查询接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-31   --       建立文件：抓拍 JPEG 存 SD 卡（/sdcard/Snapshot/日期/时间.jpg），并按
*                                     日志相同的三步分片 HTTP 通道以 logType=PHOTO 上传平台；支持 Web 按钮、
*                                     平台 0xB0 指令、串口 snap 命令与箱门开沿触发
*        V1.1    2026-12-31   --       图片上传由 configUSE_PHOTO_UPLOAD 宏控制（默认 0=关闭，仅拍照存 SD；
*                                     1=开启，存 SD 并上传平台）
*        V1.2    2026-12-31   --       新增 camera_photo_door_open_event()：供控制板开门事件（0xC1/0xC2/镜像沿）
*                                     触发异步抓拍，存储与上传流程完全复用现有 camera_photo 逻辑
*********************************************************************************************************
*/
#ifndef __CAMERA_PHOTO_H
#define __CAMERA_PHOTO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 抓拍触发来源 */
typedef enum
{
    CAMERA_PHOTO_SRC_WEB = 0,       /* 本地 Web“拍照测试”按钮 */
    CAMERA_PHOTO_SRC_PLATFORM,      /* 平台下发抓拍指令（0xB0） */
    CAMERA_PHOTO_SRC_DOOR,          /* 箱门由关变开自动抓拍 */
    CAMERA_PHOTO_SRC_SHELL,         /* 串口 shell snap 命令 */
} camera_photo_src_t;

/* 供外部调用的函数声明 */
void camera_photo_task_create(void);                         // 创建抓拍后台任务（幂等，由 start.c 调用；是否上传受 configUSE_PHOTO_UPLOAD 控制）
void camera_photo_door_open_event(void);                     // 箱门开启事件通知：非阻塞合并入队，由后台任务走现有“抓拍->存SD(->按宏上传)”流程
int  camera_photo_trigger(uint8_t src);                      // 异步触发一次“抓拍->存SD(->按宏上传平台)”；0受理 1摄像头/任务未就绪 -1忙
uint8_t camera_photo_is_busy(void);                          // 是否正在抓拍或上传（1忙 0空闲）
int  camera_photo_get_last_ret(void);                        // 最近一次结果：0成功；>0抓拍/SD错误码(1,2,3,5,6)；<0上传错误码
const char *camera_photo_get_upload_state(void);             // 当前/最近上传状态描述字符串（供 Web 显示）

#ifdef __cplusplus
}
#endif

#endif /* __CAMERA_PHOTO_H */
/******************************************  (END OF FILE) **********************************************/
