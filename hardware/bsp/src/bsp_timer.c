/*
*********************************************************************************************************
*    函 数 名: 定时器驱动模块
*    功能说明: bsp_timer.c
*    形    参: V1.0
*    返 回 值: 周期定时器的初始化、启停与到期回调
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；基于 GPTimer 的周期定时器
*********************************************************************************************************
*/
#include "bsp_timer.h"
#include "esp_log.h"
#include "driver/gptimer.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>

static const char *TAG = "bsp_timer";

#define TIMER_RESOLUTION_HZ    (1000000)   // 定时器分辨率 1MHz，1 计数 = 1us
#define TIMER_TEST_PERIOD_MS   (1000)      // 测试周期 ms

/* 定时器状态变量 */
static gptimer_handle_t s_timer_handle = NULL;
static volatile uint32_t s_timer_count = 0;
static volatile TIMER_CALLBACK s_timer_callback = NULL;

/*
*********************************************************************************************************
*    函 数 名: timer_alarm_cb
*    功能说明: 定时器到期中断回调，到期次数加 1，并调用用户回调
*    形    参: timer    : 定时器句柄
*               edata    : 事件数据（未使用）
*               user_ctx : 用户数据（未使用）
*    返 回 值: true = 自动重装载，继续下一次定时
*********************************************************************************************************
*/
static bool timer_alarm_cb(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *user_ctx)
{
    (void)timer;
    (void)edata;
    (void)user_ctx;

    s_timer_count++;
    if (s_timer_callback != NULL)
    {
        s_timer_callback();
    }

    return true;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_TimerInit
*    功能说明: 初始化通用定时器并启动，周期为 period_ms，到期后自动重装载
*    形    参: period_ms : 定时周期 ms（最小 1）
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_TimerInit(uint32_t period_ms)
{
    const gptimer_config_t timer_cfg = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = TIMER_RESOLUTION_HZ,
    };
    const gptimer_event_callbacks_t cbs = {
        .on_alarm = timer_alarm_cb,
    };
    const gptimer_alarm_config_t alarm_cfg = {
        .alarm_count = (uint64_t)period_ms * (TIMER_RESOLUTION_HZ / 1000),
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };

    if (period_ms == 0)
    {
        period_ms = 1;
    }

    if (s_timer_handle == NULL)
    {
        ESP_ERROR_CHECK(gptimer_new_timer(&timer_cfg, &s_timer_handle));
        ESP_ERROR_CHECK(gptimer_register_event_callbacks(s_timer_handle, &cbs, NULL));
    }

    ESP_ERROR_CHECK(gptimer_set_alarm_action(s_timer_handle, &alarm_cfg));
    bsp_TimerStart();
}

/*
*********************************************************************************************************
*    函 数 名: bsp_TimerStart
*    功能说明: 启动定时器（计数从 0 开始）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_TimerStart(void)
{
    if (s_timer_handle == NULL)
    {
        return;
    }

    ESP_ERROR_CHECK(gptimer_enable(s_timer_handle));
    ESP_ERROR_CHECK(gptimer_start(s_timer_handle));
}

/*
*********************************************************************************************************
*    函 数 名: bsp_TimerStop
*    功能说明: 停止定时器
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_TimerStop(void)
{
    if (s_timer_handle == NULL)
    {
        return;
    }

    ESP_ERROR_CHECK(gptimer_stop(s_timer_handle));
    ESP_ERROR_CHECK(gptimer_disable(s_timer_handle));
}

/*
*********************************************************************************************************
*    函 数 名: bsp_TimerSetCallback
*    功能说明: 设置定时器到期回调函数（在中断中执行，不要调用阻塞函数）
*    形    参: cb : 回调函数，NULL 表示不回调
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_TimerSetCallback(TIMER_CALLBACK cb)
{
    s_timer_callback = cb;
}

/*
*********************************************************************************************************
*    函 数 名: bsp_TimerGetCount
*    功能说明: 获取定时器到期次数
*    形    参: 无
*    返 回 值: 到期次数
*********************************************************************************************************
*/
uint32_t bsp_TimerGetCount(void)
{
    return s_timer_count;
}

/*
*********************************************************************************************************
*    函 数 名: timer_test
*    功能说明: 定时器测试任务，每秒打印一次到期次数
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void timer_test_task(void *arg)
{
    uint32_t last_count = 0;
    uint32_t count;

    (void)arg;
    while (1)
    {
        count = bsp_TimerGetCount();
        if (count != last_count)
        {
            ESP_LOGI(TAG, "TIMER: %u", (unsigned int)count);
            last_count = count;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/*
*********************************************************************************************************
*    函 数 名: timer_test
*    功能说明: 以 1s 周期启动定时器，并创建任务打印到期次数
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void timer_test(void)
{
    bsp_TimerInit(TIMER_TEST_PERIOD_MS);
    xTaskCreate(timer_test_task, "timer_test", 4096, NULL, 5, NULL);
}
/******************************************  (END OF FILE) **********************************************/
