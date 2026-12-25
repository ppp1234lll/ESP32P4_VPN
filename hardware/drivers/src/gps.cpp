/*
*********************************************************************************************************
*    函 数 名: 北斗GPS驱动模块
*    功能说明: gps.cpp；C 接口实现，内部使用 espressif/espp gps 组件解析 NMEA 定位数据
*    形    参: 无
*    返 回 值: 无
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；基于 espp::Gps 组件，on_fix 回调缓存定位数据
*        V1.1    2026-12-21   --       修复 -Werror=missing-field-initializers：{0} 改为 {} 值初始化
*        V1.2    2026-12-25   --       校正 UART3 接线，测试时显示校验通过的 NMEA 语句总数
*********************************************************************************************************
*/
#include "gps.h"
#include "gps.hpp"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <mutex>
#include <atomic>
#include <cstdio>

/* 组件实例与定位数据缓存 */
static espp::Gps *s_gps = nullptr;
static GPS_Data s_gps_data{};
static int64_t s_last_update_ms = 0;
static std::mutex s_data_mutex;
static std::atomic<uint32_t> s_nmea_count{0};

/* 统计组件校验通过的语句，未定位时也能判断接收链路是否有数据。 */
static void gps_on_sentence(std::string_view)
{
    s_nmea_count.fetch_add(1, std::memory_order_relaxed);
}

/*
*********************************************************************************************************
*    函 数 名: gps_on_fix
*    功能说明: 定位数据回调，由 espp::Gps 在解析出一帧定位数据后调用，转换并缓存结果
*    形    参: fix : 组件解析出的定位数据
*    返 回 值: 无
*********************************************************************************************************
*/
static void gps_on_fix(const espp::GpsFix &fix)
{
    GPS_Data data{};

    data.valid = fix.valid ? 1 : 0;
    data.satellites = fix.num_satellites;
    data.quality = fix.fix_quality;
    data.latitude = fix.latitude;
    data.longitude = fix.longitude;
    data.altitude = fix.altitude;
    data.hdop = fix.hdop;

    s_data_mutex.lock();
    s_gps_data = data;
    s_last_update_ms = esp_timer_get_time() / 1000;
    s_data_mutex.unlock();
}

/*
*********************************************************************************************************
*    函 数 名: gps_init
*    功能说明: 创建 espp::Gps 实例，配置 UART3（TX=GPIO12，RX=GPIO13）9600，构造后自动启动接收任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void gps_init(void)
{
    if (s_gps != nullptr)
    {
        return;
    }

    espp::Gps::Config config;
    config.uart_port = GPS_UART_NUM;
    config.tx_io_num = GPS_TX_GPIO;
    config.rx_io_num = GPS_RX_GPIO;
    config.baud_rate = GPS_BAUD_RATE;
    config.on_fix = gps_on_fix;
    config.on_sentence = gps_on_sentence;

    s_gps = new espp::Gps(config);
}

/*
*********************************************************************************************************
*    函 数 名: gps_get_data
*    功能说明: 读取当前缓存的定位数据
*    形    参: data : 读取结果
*    返 回 值: 无
*********************************************************************************************************
*/
void gps_get_data(GPS_Data *data)
{
    if (data == nullptr)
    {
        return;
    }

    s_data_mutex.lock();
    *data = s_gps_data;
    s_data_mutex.unlock();
}

/*
*********************************************************************************************************
*    函 数 名: gps_is_valid
*    功能说明: 判断定位是否有效（超过 3 秒未收到定位数据视为无效）
*    形    参: 无
*    返 回 值: 1 = 有效，0 = 无效
*********************************************************************************************************
*/
uint8_t gps_is_valid(void)
{
    uint8_t valid;

    s_data_mutex.lock();
    if ((esp_timer_get_time() / 1000 - s_last_update_ms) > 3000)
    {
        valid = 0;
    }
    else
    {
        valid = s_gps_data.valid;
    }
    s_data_mutex.unlock();

    return valid;
}

/*
*********************************************************************************************************
*    函 数 名: gps_test_task
*    功能说明: 北斗GPS测试任务，每秒打印一次定位数据
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void gps_test_task(void *arg)
{
    GPS_Data data{};

    (void)arg;
    while (1)
    {
        gps_get_data(&data);
        printf("GPS: valid=%d sats=%d quality=%d lat=%.6f lon=%.6f alt=%.1fm hdop=%.1f nmea=%u\r\n",
               (int)gps_is_valid(), data.satellites, data.quality,
               data.latitude, data.longitude, data.altitude, data.hdop,
               (unsigned int)s_nmea_count.load(std::memory_order_relaxed));
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/*
*********************************************************************************************************
*    函 数 名: gps_test
*    功能说明: 创建北斗GPS测试任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void gps_test(void)
{
    xTaskCreate(gps_test_task, "gps_test", 4096, NULL, 5, NULL);
}
/******************************************  (END OF FILE) **********************************************/
