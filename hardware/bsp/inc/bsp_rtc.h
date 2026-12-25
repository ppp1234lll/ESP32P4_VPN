/*
*********************************************************************************************************
*    函 数 名: RTC 驱动模块
*    功能说明: bsp_rtc.h
*    形    参: V1.0
*    返 回 值: 头文件
*    说    明: 使用 ESP32-P4 内置 RTC（通过 ESP-IDF 系统时间接口读写），不需要外部 RTC 芯片
*              时区固定为北京时间（UTC+8）；断电后时间丢失，上电需重新设置时间
*********************************************************************************************************
*/
#ifndef _BSP_RTC_H_
#define _BSP_RTC_H_

#include <stdint.h>

#define RTC_TZ                  "CST-8"                                 // 时区：北京时间
#define RTC_VALID_YEAR          2024                                    // 年份大于等于该值视为时间有效
#define RTC_DEFAULT_YEAR        2024                                    // 上电时间无效时的默认年份

/* RTC 时间结构体 */
typedef struct
{
    int year;                         // 年（如 2026）
    int month;                        // 月 1-12
    int day;                          // 日 1-31
    int hour;                         // 时 0-23
    int minute;                       // 分 0-59
    int second;                       // 秒 0-59
    int weekday;                      // 星期 0=周日，1-6=周一至周六
} RTC_Time;

/* 供外部调用的函数声明 */
void bsp_InitRtc(void);                                            // RTC初始化（设置时区，时间无效时写入默认时间）
uint8_t rtc_is_valid(void);                                        // 判断时间是否有效：1=有效，0=无效
void rtc_set_time(const RTC_Time *rtc_time);                       // 设置时间
void rtc_get_time(RTC_Time *rtc_time);                             // 读取时间
void rtc_test(void);                                               // RTC测试（每秒串口打印时间）

#endif
/******************************************  (END OF FILE) **********************************************/
