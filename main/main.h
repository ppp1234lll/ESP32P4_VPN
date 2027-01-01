/*
*********************************************************************************************************
*    函 数 名: 头文件汇总
*    功能说明: main.h；全工程统一头文件汇总与软件/硬件/协议版本号（对应参考例程 main.h）
*    形    参: V1.6
*    返 回 值: 头文件
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；汇总 main.c 所需头文件，定义软件版本号与硬件名称
*        V1.1    2026-12-21   --       增加以太网驱动头文件
*        V1.2    2026-12-26   --       SOFT_NO_STR/HARD_NO_STR 加 #ifndef 保护并统一版本号
*        V1.3    2026-12-26   --       并入原 tasks/inc/app_biz.h 的全部汇总内容与 COM_DATA_VERSION/DEVICE_TYPE，
*                                      全工程（main、tasks 等）统一只使用这一个 main.h
*        V1.5   2026-12-28   --       新增 LWIP 组件功能模块头文件汇总（ping/tcp_client/snmp_udp/onvif/port_scan/
*                                      udp_multicast/rtsp_client），eth.c 只保留任务调度
*        V1.6    2026-12-28   --       local_web.h 随 local_web.c 迁入 LWIP/web_server，汇总位置归入 LWIP 段
*        V1.7    2026-12-28   --       新增 gsm_flow.h（4G 模块全流程追踪，供 Web 界面展示）
*        V1.8    2026-12-31   --       新增 camera_photo.h（USB 摄像头抓拍存 SD 卡并上传平台模块接口）
*        V1.9    2026-12-31   --       新增 ctrl_board.h（控制板串口通信协议模块接口）
*********************************************************************************************************
*/
#ifndef _MAIN_H_
#define _MAIN_H_

/*
*********************************************************************************************************
*                                        程序版本号
*********************************************************************************************************
*/
#ifndef SOFT_NO_STR
#define SOFT_NO_STR             "1.1.0.20261226"                         // 软件版本号
#endif
#ifndef HARD_NO_STR
#define HARD_NO_STR             "ESP32P4-VPN"                            // 硬件名称
#endif
#ifndef COM_DATA_VERSION
#define COM_DATA_VERSION        0x11                                     // 通信协议数据版本号
#endif

/*
*********************************************************************************************************
*                                      设备类型
*********************************************************************************************************
*/
// 老筑基版 (8157)       0x0100
// 老筑基版 (高新雪亮)   0x0101
// 简约版                0x0200
// 新筑基版(新8157)      0x0300
// YX市电 STM32          0x0400
// YX市电 GD32           0x0401
// YX市电VPN GD32       0x0403
// YX太阳能 GD32         0x0500
// 方云太阳能改版GD32    0x0501
// 红绿灯                0x0600
// 箱门监测              0x0700
// 电控终端              0x0800
// 交警                  0x0900
// 嵌入式T113            0x0A00
// 地震局检测            0x0C00
// ESP32VPN             0x0D00

#define DEVICE_TYPE      0x0D00  

/*
*********************************************************************************************************
*                                         功能配置
*********************************************************************************************************
*/
#include "config.h"

/*
*********************************************************************************************************
*                                         标准库
*********************************************************************************************************
*/
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <time.h>
#include <ctype.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>

/*
*********************************************************************************************************
*                                   FreeRTOS 与 ESP-IDF 服务
*********************************************************************************************************
*/
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/event_groups.h"
#include "esp_system.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "esp_netif.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lwip/ip_addr.h"
#include "lwip/netdb.h"
#include "lwip/err.h"

/*
*********************************************************************************************************
*                                         板级驱动
*********************************************************************************************************
*/
#include "bsp_chip_info.h"
#include "bsp_led.h"
#include "bsp_elock.h"
#include "bsp_key.h"
#include "bsp_rs485.h"
#include "bsp_timer.h"
#include "bsp_wdt.h"
#include "bsp_rtc.h"
#include "bsp_uart.h"

/*
*********************************************************************************************************
*                                         外接器件驱动
*********************************************************************************************************
*/
#include "sdcard.h"
#include "ml353.h"
#include "uvc.h"
#include "gps.h"
#include "ethernet.h"

/*
*********************************************************************************************************
*                                         应用
*********************************************************************************************************
*/
#include "shell.h"

/*
*********************************************************************************************************
*                                   业务任务与协议头文件
*********************************************************************************************************
*/
#include "app.h"
#include "start.h"
#include "dtu.h"
#include "det.h"
#include "save.h"
#include "send.h"
#include "eth.h"
#include "gsm.h"
#include "gsm_flow.h"
#include "com.h"
#include "ctrl_board.h"
#include "error.h"
#include "log.h"
#include "update.h"
#include "update_http.h"
#include "upload.h"
#include "upload_http.h"
#include "crc.h"
#include "convert.h"
#include "alarm.h"
#include "cam_tunnel.h"
#include "camera_photo.h"

/*
*********************************************************************************************************
*                                   LWIP 组件（有线以太网功能模块）
*********************************************************************************************************
*/
#include "lwip_ping.h"
#include "tcp_client.h"
#include "snmp_udp.h"
#include "onvif.h"
#include "port_scan.h"
#include "udp_multicast.h"
#include "rtsp_task.h"
#include "local_web.h"

#endif
/******************************************  (END OF FILE) **********************************************/
