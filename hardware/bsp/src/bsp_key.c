/*
*********************************************************************************************************
*    函 数 名: 按键驱动模块
*    功能说明: bsp_key.c
*    形    参: V1.0
*    返 回 值: 复位按键与PWR检测的初始化与事件上报
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-19   --       建立文件；使用 espressif/button 组件，支持长按与6次短按
*        V1.1    2026-12-19   --       增加 PWR 检测（GPIO23，低电平有效），按按键方式上报
*********************************************************************************************************
*/
#include "bsp_key.h"
#include "esp_log.h"
#include "button_gpio.h"
#include "iot_button.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>

static const char *TAG = "bsp_key";

/*
	3、按键（低电平有效）：

		复位按键 S1 : GPIO2（R16 10K 上拉到 VCC3V3，按下接地）
		PWR 检测    : GPIO23（PWR-TST，R41 10K 上拉到 VCC3V3；VCC12V 经 R42 30K/R43 4.7K
		              驱动 Q4 S8050 导通时拉低，即 VCC12V 存在时为低电平）
*/
#define KEY_LONG_TIME           (3000)  /* 长按判定时间 ms */
#define KEY_CLICK_INTERVAL      (800)   /* 连续短按最大间隔 ms */
#define KEY_SIX_CLICK_NUM       (6)     /* 触发事件所需短按次数 */

/* 按键状态变量 */
static button_handle_t s_key_handle = NULL;
static button_handle_t s_pwr_handle = NULL;
static volatile KEY_EVENT s_key_event = KEY_NONE;
static volatile uint8_t s_pwr_present = 0;   /* 1=VCC12V 存在，0=无 */
static portMUX_TYPE s_key_lock = portMUX_INITIALIZER_UNLOCKED;

/*
*********************************************************************************************************
*    函 数 名: key_set_event
*    功能说明: 记录按键事件
*    形    参: event : 按键事件
*    返 回 值: 无
*********************************************************************************************************
*/
static void key_set_event(KEY_EVENT event)
{
    taskENTER_CRITICAL(&s_key_lock);
    s_key_event = event;
    taskEXIT_CRITICAL(&s_key_lock);
}

/*
*********************************************************************************************************
*    函 数 名: key_long_press_cb
*    功能说明: 长按事件回调
*    形    参: button_handle : 按键句柄
*               usr_data      : 用户数据（未使用）
*    返 回 值: 无
*********************************************************************************************************
*/
static void key_long_press_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    key_set_event(KEY_EVENT_LONG);
}

/*
*********************************************************************************************************
*    函 数 名: key_multiple_click_cb
*    功能说明: 6次短按事件回调
*    形    参: button_handle : 按键句柄
*               usr_data      : 用户数据（未使用）
*    返 回 值: 无
*********************************************************************************************************
*/
static void key_multiple_click_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    key_set_event(KEY_SIX_CLICK);
}

/*
*********************************************************************************************************
*    函 数 名: pwr_press_down_cb
*    功能说明: PWR检测按下回调（PWR-TST 为低电平，即 VCC12V 接入）
*    形    参: button_handle : 按键句柄
*               usr_data      : 用户数据（未使用）
*    返 回 值: 无
*********************************************************************************************************
*/
static void pwr_press_down_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    s_pwr_present = 1;
    key_set_event(KEY_EVENT_PWR_ON);
}

/*
*********************************************************************************************************
*    函 数 名: pwr_press_up_cb
*    功能说明: PWR检测松开回调（PWR-TST 恢复高电平，即 VCC12V 断开）
*    形    参: button_handle : 按键句柄
*               usr_data      : 用户数据（未使用）
*    返 回 值: 无
*********************************************************************************************************
*/
static void pwr_press_up_cb(void *button_handle, void *usr_data)
{
    (void)button_handle;
    (void)usr_data;
    s_pwr_present = 0;
    key_set_event(KEY_EVENT_PWR_OFF);
}

/*
*********************************************************************************************************
*    函 数 名: bsp_InitKey
*    功能说明: 初始化复位按键（GPIO2）与PWR检测（GPIO23），均为低电平有效、外部10K上拉；
*              复位按键注册长按与6次短按回调，PWR检测注册按下与松开回调
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitKey(void)
{
    const button_config_t btn_cfg = {
        .long_press_time = KEY_LONG_TIME,
        .short_press_time = KEY_CLICK_INTERVAL,
    };
    const button_gpio_config_t reset_gpio_cfg = {
        .gpio_num = RESET_KEY_GPIO,
        .active_level = 0,              /* 低电平有效 */
        .disable_pull = true,           /* 外部 R16 10K 上拉 */
    };
    const button_gpio_config_t pwr_gpio_cfg = {
        .gpio_num = PWR_KEY_GPIO,
        .active_level = 0,              /* 低电平有效：VCC12V 存在时 Q4 导通拉低 */
        .disable_pull = true,           /* 外部 R41 10K 上拉 */
    };
    button_event_args_t args = {
        .multiple_clicks = {
            .clicks = KEY_SIX_CLICK_NUM,
        },
    };

    ESP_ERROR_CHECK(iot_button_new_gpio_device(&btn_cfg, &reset_gpio_cfg, &s_key_handle));
    ESP_ERROR_CHECK(iot_button_register_cb(s_key_handle, BUTTON_LONG_PRESS_START, NULL, key_long_press_cb, NULL));
    ESP_ERROR_CHECK(iot_button_register_cb(s_key_handle, BUTTON_MULTIPLE_CLICK, &args, key_multiple_click_cb, NULL));

    ESP_ERROR_CHECK(iot_button_new_gpio_device(&btn_cfg, &pwr_gpio_cfg, &s_pwr_handle));
    ESP_ERROR_CHECK(iot_button_register_cb(s_pwr_handle, BUTTON_PRESS_DOWN, NULL, pwr_press_down_cb, NULL));
    ESP_ERROR_CHECK(iot_button_register_cb(s_pwr_handle, BUTTON_PRESS_UP, NULL, pwr_press_up_cb, NULL));
}

/*
*********************************************************************************************************
*    函 数 名: key_get_event
*    功能说明: 获取按键事件并清除
*    形    参: 无
*    返 回 值: 按键事件（KEY_NONE/KEY_EVENT_LONG/KEY_SIX_CLICK/KEY_EVENT_PWR_ON/KEY_EVENT_PWR_OFF）
*********************************************************************************************************
*/
KEY_EVENT key_get_event(void)
{
    KEY_EVENT event;

    taskENTER_CRITICAL(&s_key_lock);
    event = s_key_event;
    s_key_event = KEY_NONE;
    taskEXIT_CRITICAL(&s_key_lock);

    return event;
}

/*
*********************************************************************************************************
*    函 数 名: key_pwr_is_present
*    功能说明: 获取PWR检测状态
*    形    参: 无
*    返 回 值: 1 = VCC12V 存在，0 = 无
*********************************************************************************************************
*/
uint8_t key_pwr_is_present(void)
{
    return s_pwr_present;
}

/*
*********************************************************************************************************
*    函 数 名: key_test
*    功能说明: 按键测试，打印长按、6次短按与PWR检测事件
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void key_test(void)
{
    KEY_EVENT event;

    while(1)
    {
        event = key_get_event();
        if(event == KEY_EVENT_LONG)
        {
            ESP_LOGI(TAG, "KEY: long press");
        }
        else if(event == KEY_SIX_CLICK)
        {
            ESP_LOGI(TAG, "KEY: 6 short press");
        }
        else if(event == KEY_EVENT_PWR_ON)
        {
            ESP_LOGI(TAG, "KEY: PWR on (12V present)");
        }
        else if(event == KEY_EVENT_PWR_OFF)
        {
            ESP_LOGI(TAG, "KEY: PWR off (12V absent)");
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
/******************************************  (END OF FILE) **********************************************/
