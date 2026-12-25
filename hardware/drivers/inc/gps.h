/*
*********************************************************************************************************
*    函 数 名: 北斗GPS驱动模块
*    功能说明: gps.h；基于 espressif/espp gps 组件的 C 语言接口封装
*    形    参: 无
*    返 回 值: 无
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；封装 espp::Gps，提供 C 接口
*        V1.1    2026-12-25   --       按模组端 BDS_RX、BDS_TX 网络名配置 UART3
*********************************************************************************************************
*/
#ifndef _GPS_H_
#define _GPS_H_

#include <stdint.h>
#include "driver/gpio.h"
#include "driver/uart.h"

#ifdef __cplusplus
extern "C" {
#endif

/* BDS_RX、BDS_TX 以北斗模组为参照，以下收发方向以 ESP32-P4 为参照。 */
#define GPS_UART_NUM            UART_NUM_3                              // 北斗GPS 使用 UART3
#define GPS_TX_GPIO             GPIO_NUM_12                             // ESP TX -> BDS_RX
#define GPS_RX_GPIO             GPIO_NUM_13                             // ESP RX <- BDS_TX
#define GPS_BAUD_RATE           (9600)                                  // 模块默认波特率

/* 定位数据结构体 */
typedef struct
{
    uint8_t valid;                // 定位有效标志：1=有效，0=无效
    uint8_t satellites;           // 参与定位的卫星数
    uint8_t quality;              // 定位质量：0=无效，1=GPS定位，2=差分定位
    double latitude;              // 纬度（十进制度，北纬为正）
    double longitude;             // 经度（十进制度，东经为正）
    double altitude;              // 海拔高度 m
    double hdop;                  // 水平精度因子
} GPS_Data;

/* 供外部调用的函数声明 */
void gps_init(void);                                                 // 北斗GPS初始化（创建 espp::Gps 实例）
void gps_get_data(GPS_Data *data);                                   // 读取当前定位数据
uint8_t gps_is_valid(void);                                          // 判断定位是否有效
void gps_test(void);                                                 // 北斗GPS测试（每秒打印定位数据）

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
