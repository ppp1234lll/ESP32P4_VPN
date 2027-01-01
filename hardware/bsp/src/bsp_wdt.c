/*
*********************************************************************************************************
*    函 数 名: 看门狗驱动模块
*    功能说明: bsp_wdt.c
*    形    参: V1.0
*    返 回 值: 硬件看门狗与软件看门狗
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；WDI=GPIO15 脉冲喂狗 + 任务看门狗，宏定义开关
*        V1.1    2026-12-21   --       软件看门狗改为按任务监控，增加 wdt_subscribe()，wdt_init() 不再加入当前任务
*        V1.2    2026-12-25   --       WDI 改为 GPIO16，500ms 喂狗；复用系统任务看门狗，防止重复创建任务
*********************************************************************************************************
*/
#include "bsp_wdt.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_rom_sys.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdatomic.h>

static const char *TAG = "bsp_wdt";

#define WDT_TEST_FEED_PERIOD_MS (500)       /* SGM706B 的硬件超时典型值为 1.6s */

/* 看门狗状态变量 */
static bool s_ready = false;
static TaskHandle_t s_feed_task = NULL;
static atomic_uint s_feed_count = 0;

/*
*********************************************************************************************************
*    函 数 名: wdt_hw_feed
*    功能说明: 硬件看门狗喂狗，WDI 引脚输出一个高脉冲
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void wdt_hw_feed(void)
{
#if WDT_HW_ENABLE
    gpio_set_level(WDT_HW_GPIO, 1);
    esp_rom_delay_us(WDT_HW_PULSE_US);
    gpio_set_level(WDT_HW_GPIO, 0);
#endif
}

/*
*********************************************************************************************************
*    函 数 名: wdt_init
*    功能说明: 看门狗初始化。硬件看门狗：WDI 配置为输出并保持低电平；软件看门狗：初始化任务看门狗
*              已由系统初始化时只重新配置，各任务通过 wdt_subscribe() 单独订阅
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void wdt_init(void)
{
    if (s_ready)
    {
        return;
    }
#if WDT_HW_ENABLE
    const gpio_config_t wdi_cfg = {
        .pin_bit_mask = 1ULL << WDT_HW_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };

    ESP_ERROR_CHECK(gpio_config(&wdi_cfg));
    ESP_ERROR_CHECK(gpio_set_level(WDT_HW_GPIO, 0));
    wdt_hw_feed();
#endif

#if WDT_SW_ENABLE
    const esp_task_wdt_config_t sw_cfg = {
        .timeout_ms = WDT_SW_TIMEOUT_MS,
        .idle_core_mask = 0,                  /* 不监控空闲任务，只监控主动加入的任务 */
        .trigger_panic = (WDT_SW_PANIC != 0),
    };

#if CONFIG_ESP_TASK_WDT_INIT
    ESP_ERROR_CHECK(esp_task_wdt_reconfigure(&sw_cfg));
#else
    ESP_ERROR_CHECK(esp_task_wdt_init(&sw_cfg));
#endif
#endif
    s_ready = true;
}

/*
*********************************************************************************************************
*    函 数 名: wdt_subscribe
*    功能说明: 将当前任务加入软件看门狗监控，被监控的任务必须周期调用 wdt_feed()
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void wdt_subscribe(void)
{
#if WDT_SW_ENABLE
    if (s_ready && esp_task_wdt_status(NULL) != ESP_OK)
    {
        ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    }
#endif
}

/*
*********************************************************************************************************
*    函 数 名: wdt_feed
*    功能说明: 喂狗，硬件看门狗输出脉冲，软件看门狗复位当前任务的计时；
*              调用间隔须同时满足外部 WDI 和任务看门狗的超时要求
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void wdt_feed(void)
{
    if (!s_ready)
    {
        return;
    }
    wdt_hw_feed();

#if WDT_SW_ENABLE
    if (esp_task_wdt_status(NULL) == ESP_OK)
    {
        ESP_ERROR_CHECK(esp_task_wdt_reset());
    }
#endif
}

/*
*********************************************************************************************************
*    函 数 名: wdt_test_task
*    功能说明: 看门狗测试任务，将自身加入监控并周期喂狗
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void wdt_test_task(void *arg)
{
    (void)arg;
    wdt_subscribe();
    TickType_t last_wake = xTaskGetTickCount();
    while (1)
    {
        wdt_feed();
        atomic_fetch_add_explicit(&s_feed_count, 1, memory_order_relaxed);
        xTaskDelayUntil(&last_wake, pdMS_TO_TICKS(WDT_TEST_FEED_PERIOD_MS));
    }
}

/*
*********************************************************************************************************
*    函 数 名: wdt_test
*    功能说明: 启动时创建一次喂狗任务，shell 再次调用时只打印配置和计数
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void wdt_test(void)
{
    if (s_feed_task == NULL)
    {
        BaseType_t ret = xTaskCreate(wdt_test_task, "wdt_test", 4096, NULL, 5, &s_feed_task);
        ESP_ERROR_CHECK(ret == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    }
    ESP_LOGI(TAG, "WDT: task timeout=%d ms, WDI=GPIO%d, period=%d ms, feeds=%u",
           WDT_SW_ENABLE ? WDT_SW_TIMEOUT_MS : 0, WDT_HW_ENABLE ? WDT_HW_GPIO : -1,
           WDT_TEST_FEED_PERIOD_MS, atomic_load_explicit(&s_feed_count, memory_order_relaxed));
}
/******************************************  (END OF FILE) **********************************************/
