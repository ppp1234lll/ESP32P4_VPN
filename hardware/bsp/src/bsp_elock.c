/*
*********************************************************************************************************
*    函 数 名: 电磁锁驱动模块（XG4031B）
*    功能说明: bsp_elock.c
*    形    参: V1.0
*    返 回 值: 提供电磁锁点动开锁(高电平有效)与锁开关信号反馈读取
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       按雅江工程 elock.c 移植：GPIO53 高电平开锁 1s 自动释放，
*                                      GPIO54 反馈高=锁定/低=开锁；esp_timer 单次定时兜底释放
*********************************************************************************************************
*/
#include "bsp_elock.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>

static const char *TAG = "bsp_elock";

/*
    ESP32P4 硬件资源：
        电磁锁控制 LOCK_CTRL   : GPIO53（经 R170 1K 接 U25 与门 B 脚，与门输出经 R171 驱动 Q20 AO3400）
        电磁锁状态 LOCK_STATUS : GPIO54（P18 锁开关经 R167 1K、R114 1K 接入，R168 100K 下拉）
    控制逻辑：
        GPIO53 高电平 → U25 输出高 → Q20 导通 → 线圈通电开锁（空闲低电平）
        GPIO54 高电平=锁定，低电平=开锁（与门 A 脚接反馈节点：仅锁定状态允许开锁）
    XG4031B 规格：额定电压 DC5V/12V/24V，通电时间 ≤3s（不可长时间通电），点动 1s
*/

static volatile uint64_t s_unlock_time_us = 0U;
static volatile uint8_t  s_unlock_active  = 0U;     /* 1=当前处于开锁脉冲期间 */
static esp_timer_handle_t s_elock_timer   = NULL;
static portMUX_TYPE s_elock_lock = portMUX_INITIALIZER_UNLOCKED;

/*
*********************************************************************************************************
*    函 数 名: elock_release_now
*    功能说明: 立即释放开锁脉冲，控制脚拉低停止通电
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void elock_release_now(void)
{
    taskENTER_CRITICAL(&s_elock_lock);
    gpio_set_level(ELOCK_CTRL_GPIO, 0);
    s_unlock_active = 0U;
    taskEXIT_CRITICAL(&s_elock_lock);
}

/*
*********************************************************************************************************
*    函 数 名: elock_timer_cb
*    功能说明: 开锁脉冲单次定时器回调，到期释放控制脚
*    形    参: arg : 定时器用户参数（未使用）
*    返 回 值: 无
*********************************************************************************************************
*/
static void elock_timer_cb(void *arg)
{
    (void)arg;
    elock_release_now();
}

/*
*********************************************************************************************************
*    函 数 名: elock_init
*    功能说明: 初始化电磁锁控制与反馈引脚，默认锁定，创建单次释放定时器
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void elock_init(void)
{
    const gpio_config_t ctrl_cfg = {
        .pin_bit_mask = (1ULL << ELOCK_CTRL_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    const gpio_config_t status_cfg = {
        .pin_bit_mask = (1ULL << ELOCK_STATUS_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,    /* 外部 R168 100K 下拉，内部下拉增强抗干扰 */
        .intr_type = GPIO_INTR_DISABLE,
    };
    const esp_timer_create_args_t timer_args = {
        .callback = elock_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "elock",
    };

    /* 控制脚：先写低电平再使能输出，避免上电瞬间误开锁 */
    gpio_set_level(ELOCK_CTRL_GPIO, 0);
    ESP_ERROR_CHECK(gpio_config(&ctrl_cfg));

    /* 反馈脚：输入，外部 R168 压降后由锁开关驱动 */
    ESP_ERROR_CHECK(gpio_config(&status_cfg));

    s_unlock_time_us = 0U;
    s_unlock_active = 0U;

    if (s_elock_timer == NULL)
    {
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_elock_timer));
    }
}

/*
*********************************************************************************************************
*    函 数 名: elock_unlock
*    功能说明: 点动开锁：拉高 GPIO53，单次定时器及 elock_poll() 双重保证 1s 后自动恢复
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void elock_unlock(void)
{
    taskENTER_CRITICAL(&s_elock_lock);
    gpio_set_level(ELOCK_CTRL_GPIO, 1);
    s_unlock_time_us = (uint64_t)esp_timer_get_time();
    s_unlock_active = 1U;
    taskEXIT_CRITICAL(&s_elock_lock);

    if (s_elock_timer != NULL)
    {
        if (esp_timer_is_active(s_elock_timer))
        {
            (void)esp_timer_restart(s_elock_timer, (uint64_t)ELOCK_PULSE_MS * 1000ULL);
        }
        else
        {
            (void)esp_timer_start_once(s_elock_timer, (uint64_t)ELOCK_PULSE_MS * 1000ULL);
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: elock_poll
*    功能说明: 开锁脉冲到期恢复；作为定时器的冗余兜底，供主循环或调度前调用
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void elock_poll(void)
{
    if ((s_unlock_active != 0U) && (((uint64_t)esp_timer_get_time() - s_unlock_time_us) >= ((uint64_t)ELOCK_PULSE_MS * 1000ULL)))
    {
        elock_release_now();
    }
}

/*
*********************************************************************************************************
*    函 数 名: elock_is_locked
*    功能说明: 读取电磁锁反馈状态（GPIO54：高=锁定，低=开锁）
*    形    参: 无
*    返 回 值: 1=已锁定，0=已开锁
*********************************************************************************************************
*/
uint8_t elock_is_locked(void)
{
    return gpio_get_level(ELOCK_STATUS_GPIO) ? 1 : 0;
}

/*
*********************************************************************************************************
*    函 数 名: elock_test
*    功能说明: 电磁锁自检：打印开锁前/脉冲中/释放后反馈状态，验证驱动与接线
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void elock_test(void)
{
    ESP_LOGI(TAG, "\r\n[ELOCK] init state: %s", elock_is_locked() ? "LOCKED" : "UNLOCKED");

    elock_unlock();
    vTaskDelay(pdMS_TO_TICKS(200));
    elock_poll();
    ESP_LOGI(TAG, "[ELOCK] during pulse: %s", elock_is_locked() ? "LOCKED" : "UNLOCKED");

    vTaskDelay(pdMS_TO_TICKS(ELOCK_PULSE_MS));
    elock_poll();
    ESP_LOGI(TAG, "[ELOCK] after pulse: %s", elock_is_locked() ? "LOCKED" : "UNLOCKED");
}
/******************************************  (END OF FILE) **********************************************/
