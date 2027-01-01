/*
*********************************************************************************************************
*    函 数 名: LED指示灯驱动模块
*    功能说明: bsp_led.c
*    形    参: V1.0
*    返 回 值: 系统/网口/4G指示灯的初始化与控制
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-19   --       建立文件；ESP-IDF GPIO 实现，闪烁由 esp_timer 1ms 定时驱动
*        V1.1    2026-12-25   --       启用电平回读，三路共用快慢闪烁逻辑，led 命令可启动和停止测试
*********************************************************************************************************
*/
#include "bsp_led.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>

static const char *TAG = "bsp_led";

/*
	1、指示灯（共阳，低电平点亮）：

		系统状态指示灯  STATE_LED : GPIO5
		网口指示灯      LAN_LED   : GPIO4
		4G指示灯        GPRS_LED  : GPIO3
*/
#define STATE_GPIO_PIN          GPIO_NUM_5
#define LAN_GPIO_PIN            GPIO_NUM_4
#define GPRS_GPIO_PIN           GPIO_NUM_3

/* 指示灯闪烁时间*/
#define FLICKER_TIME_Q          (200)
#define FLICKER_TIME            (500)

/* 模式和引脚按 LD_DEV 索引，定时器与 shell 共享。 */
static const gpio_num_t s_led_pin[LD_NUM] = {
    [LD_STATE] = STATE_GPIO_PIN,
    [LD_GPRS]  = GPRS_GPIO_PIN,
    [LD_LAN]   = LAN_GPIO_PIN,
};
static LED_STATUS s_led_mode[LD_NUM] = {LD_OFF, LD_OFF, LD_OFF};
static portMUX_TYPE s_led_lock = portMUX_INITIALIZER_UNLOCKED;
static esp_timer_handle_t s_led_timer = NULL;

/*
*********************************************************************************************************
*    函 数 名: led_timer_cb
*    功能说明: 定时器回调函数，每1ms调用一次led_flicker_control_timer_function
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void led_timer_cb(void *arg)
{
    (void)arg;
    led_flicker_control_timer_function();
}

/*
*********************************************************************************************************
*    函 数 名: bsp_InitLed
*    功能说明: 初始化指示灯控制io:默认不开启，并启动1ms闪烁定时器
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_InitLed(void)
{
    /* configure led GPIO port */
    const gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << STATE_GPIO_PIN) | (1ULL << LAN_GPIO_PIN) | (1ULL << GPRS_GPIO_PIN),
        .mode = GPIO_MODE_INPUT_OUTPUT,       // 允许 gpio_get_level 回读实际引脚电平
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));

    gpio_set_level(STATE_GPIO_PIN, 1);
    gpio_set_level(LAN_GPIO_PIN, 1);
    gpio_set_level(GPRS_GPIO_PIN, 1);

    const esp_timer_create_args_t timer_args = {
        .callback = led_timer_cb,
        .name = "led_flicker",
    };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_led_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_led_timer, 1000));
}

/*
*********************************************************************************************************
*    函 数 名: led_control_function
*    功能说明: 点亮指定的LED指示灯。
*    形    参:  dev  : 指示灯序号
*               state: 指示灯状态
*    返 回 值: 无
*********************************************************************************************************
*/
void led_control_function(LD_DEV dev, LED_STATUS state)
{
    if ((unsigned)dev >= LD_NUM || (unsigned)state > LD_FLIC_Q)
    {
        return;
    }

    taskENTER_CRITICAL(&s_led_lock);
    s_led_mode[dev] = state;
    if (state == LD_ON || state == LD_OFF)
    {
        gpio_set_level(s_led_pin[dev], state == LD_OFF);
    }
    taskEXIT_CRITICAL(&s_led_lock);
}

/*
*********************************************************************************************************
*    函 数 名: led_flicker_control_timer_function
*    功能说明: led闪动
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void led_flicker_control_timer_function(void)
{
    static uint16_t slow_count = 0;
    static uint16_t fast_count = 0;
    bool slow = ++slow_count >= FLICKER_TIME;
    bool fast = ++fast_count >= FLICKER_TIME_Q;

    if (!slow && !fast)
    {
        return;
    }
    if (slow)
    {
        slow_count = 0;
    }
    if (fast)
    {
        fast_count = 0;
    }

    taskENTER_CRITICAL(&s_led_lock);
    for (int i = 0; i < LD_NUM; i++)
    {
        if ((slow && s_led_mode[i] == LD_FLICKER) || (fast && s_led_mode[i] == LD_FLIC_Q))
        {
            gpio_set_level(s_led_pin[i], !gpio_get_level(s_led_pin[i]));
        }
    }
    taskEXIT_CRITICAL(&s_led_lock);
}

/*
*********************************************************************************************************
*    函 数 名: led_all_on
*    功能说明: led全亮
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void led_all_on(void)
{
    for (int i = 0; i < LD_NUM; i++)
    {
        led_control_function((LD_DEV)i, LD_ON);
    }
}

/*
*********************************************************************************************************
*    函 数 名: led_all_off
*    功能说明: led全灭
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void led_all_off(void)
{
    for (int i = 0; i < LD_NUM; i++)
    {
        led_control_function((LD_DEV)i, LD_OFF);
    }
}

/*
*********************************************************************************************************
*    函 数 名: led_test
*    功能说明: 首次执行三灯同步闪烁，再次执行关闭。由定时器翻转，不阻塞命令行
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void led_test(void)
{
    taskENTER_CRITICAL(&s_led_lock);
    bool stop = s_led_mode[LD_STATE] == LD_FLICKER && s_led_mode[LD_GPRS] == LD_FLICKER &&
                s_led_mode[LD_LAN] == LD_FLICKER;
    for (int i = 0; i < LD_NUM; i++)
    {
        s_led_mode[i] = stop ? LD_OFF : LD_FLICKER;
        gpio_set_level(s_led_pin[i], stop);
    }
    taskEXIT_CRITICAL(&s_led_lock);
    ESP_LOGI(TAG, "LED: %s", stop ? "off" : "blinking, run led again to stop");
}
/******************************************  (END OF FILE) **********************************************/
