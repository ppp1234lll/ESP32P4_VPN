/*
*********************************************************************************************************
*    函 数 名: RTC 驱动模块
*    功能说明: bsp_rtc.c
*    形    参: V1.0
*    返 回 值: ESP32-P4 内置 RTC 的时间读写
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；基于系统时间接口的内置 RTC 驱动，北京时间
*        V1.1    2026-12-21   --       修复形参与 time() 函数重名：time 参数改名为 rtc_time
*********************************************************************************************************
*/
#include "bsp_rtc.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

static const char *TAG = "bsp_rtc";

/*
*********************************************************************************************************
*    函 数 名: rtc_to_tm
*    功能说明: 将 RTC_Time 转换为 struct tm，并计算星期
*    形    参: time : RTC 时间
*               tm   : 转换结果
*    返 回 值: 无
*********************************************************************************************************
*/
static void rtc_to_tm(const RTC_Time *time, struct tm *tm)
{
    memset(tm, 0, sizeof(struct tm));
    tm->tm_year = time->year - 1900;
    tm->tm_mon = time->month - 1;
    tm->tm_mday = time->day;
    tm->tm_hour = time->hour;
    tm->tm_min = time->minute;
    tm->tm_sec = time->second;
    tm->tm_isdst = 0;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_InitRtc
*    功能说明: RTC 初始化：设置时区为北京时间；当前时间无效时写入默认时间
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitRtc(void)
{
    RTC_Time default_time = {RTC_DEFAULT_YEAR, 1, 1, 0, 0, 0, 1};

    setenv("TZ", RTC_TZ, 1);
    tzset();

    if (rtc_is_valid() == 0)
    {
        ESP_LOGI(TAG, "RTC: time invalid, set to default");
        rtc_set_time(&default_time);
    }
}

/*
*********************************************************************************************************
*    函 数 名: rtc_is_valid
*    功能说明: 判断当前时间是否有效（年份达到 RTC_VALID_YEAR）
*    形    参: 无
*    返 回 值: 1 = 有效，0 = 无效
*********************************************************************************************************
*/
uint8_t rtc_is_valid(void)
{
    RTC_Time time;

    rtc_get_time(&time);

    return (time.year >= RTC_VALID_YEAR) ? 1 : 0;
}

/*
*********************************************************************************************************
*    函 数 名: rtc_set_time
*    功能说明: 设置 RTC 时间
*    形    参: rtc_time : 待写入的时间
*    返 回 值: 无
*********************************************************************************************************
*/
void rtc_set_time(const RTC_Time *rtc_time)
{
    struct tm tm;
    struct timeval tv;

    rtc_to_tm(rtc_time, &tm);
    tv.tv_sec = mktime(&tm);
    tv.tv_usec = 0;
    settimeofday(&tv, NULL);
}

/*
*********************************************************************************************************
*    函 数 名: rtc_get_time
*    功能说明: 读取 RTC 当前时间
*    形    参: rtc_time : 读取结果
*    返 回 值: 无
*********************************************************************************************************
*/
void rtc_get_time(RTC_Time *rtc_time)
{
    time_t now;
    struct tm tm;

    time(&now);
    localtime_r(&now, &tm);
    rtc_time->year = tm.tm_year + 1900;
    rtc_time->month = tm.tm_mon + 1;
    rtc_time->day = tm.tm_mday;
    rtc_time->hour = tm.tm_hour;
    rtc_time->minute = tm.tm_min;
    rtc_time->second = tm.tm_sec;
    rtc_time->weekday = tm.tm_wday;
}

/*
*********************************************************************************************************
*    函 数 名: rtc_test_task
*    功能说明: RTC 测试任务，每秒读取并打印一次时间
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void rtc_test_task(void *arg)
{
    static const char *week_name[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    RTC_Time rtc_time;

    (void)arg;
    while (1)
    {
        rtc_get_time(&rtc_time);
        ESP_LOGI(TAG, "RTC: %04d-%02d-%02d %02d:%02d:%02d %s",
               rtc_time.year, rtc_time.month, rtc_time.day,
               rtc_time.hour, rtc_time.minute, rtc_time.second, week_name[rtc_time.weekday]);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/*
*********************************************************************************************************
*    函 数 名: rtc_test
*    功能说明: 创建 RTC 测试任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void rtc_test(void)
{
    xTaskCreate(rtc_test_task, "rtc_test", 4096, NULL, 5, NULL);
}
/******************************************  (END OF FILE) **********************************************/
