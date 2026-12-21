/*
*********************************************************************************************************
*    函 数 名: LED指示灯驱动模块
*    功能说明: bsp_led.c
*    形    参: V1.0
*    返 回 值: 系统/网口/4G指示灯的初始化与控制
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-19   --       建立文件；ESP-IDF GPIO 实现，闪烁由 esp_timer 1ms 定时驱动
*********************************************************************************************************
*/
#include "bsp_led.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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

/* 指示灯状态变量*/
typedef struct
{
    uint8_t gprs;
    uint8_t lan;
    uint8_t state;
} led_flicker_t;

led_flicker_t sg_ledflicker_t = {0};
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
        .mode = GPIO_MODE_OUTPUT,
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
    switch(dev)
    {
        case LD_STATE:  // 系统运行指示灯
            sg_ledflicker_t.state = state;
            if((state == LD_ON) || (state == LD_OFF))
                gpio_set_level(STATE_GPIO_PIN, (uint32_t)state);
        break;

        case LD_GPRS:  // 4G指示灯
            sg_ledflicker_t.gprs = state;
            if((state == LD_ON) || (state == LD_OFF))
                gpio_set_level(GPRS_GPIO_PIN, (uint32_t)state);
        break;

        case LD_LAN:   // 有线指示灯
            sg_ledflicker_t.lan = state;
            if((state == LD_ON) || (state == LD_OFF))
                gpio_set_level(LAN_GPIO_PIN, (uint32_t)state);
        break;

        default:        break;
    }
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
    static uint16_t count   = 0;
    static uint16_t count3  = 0;

    count++;
    if(count > FLICKER_TIME)
    {
        count = 0;
        if(sg_ledflicker_t.gprs == LD_FLICKER)        /* 显示无线网络状态 */
        {
            gpio_set_level(GPRS_GPIO_PIN, !gpio_get_level(GPRS_GPIO_PIN));
        }

        if(sg_ledflicker_t.lan == LD_FLICKER)        /* 显示有线网络状态 */
        {
            gpio_set_level(LAN_GPIO_PIN, !gpio_get_level(LAN_GPIO_PIN));
        }

        if(sg_ledflicker_t.state == LD_FLICKER)     /* 系统状态灯 */
        {
            gpio_set_level(STATE_GPIO_PIN, !gpio_get_level(STATE_GPIO_PIN));
        }
    }

    count3++;
    if(count3 > FLICKER_TIME_Q)
    {
        count3 = 0;
        if(sg_ledflicker_t.gprs == LD_FLIC_Q)        /* 显示无线网络状态 */
            gpio_set_level(GPRS_GPIO_PIN, !gpio_get_level(GPRS_GPIO_PIN));

        if(sg_ledflicker_t.lan == LD_FLIC_Q)        /* 显示有线网络状态 */
            gpio_set_level(LAN_GPIO_PIN, !gpio_get_level(LAN_GPIO_PIN));
    }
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
    gpio_set_level(STATE_GPIO_PIN, 0);
    gpio_set_level(LAN_GPIO_PIN, 0);
    gpio_set_level(GPRS_GPIO_PIN, 0);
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
    gpio_set_level(STATE_GPIO_PIN, 1);
    gpio_set_level(LAN_GPIO_PIN, 1);
    gpio_set_level(GPRS_GPIO_PIN, 1);
}

/*
*********************************************************************************************************
*    函 数 名: led_test
*    功能说明: led测试
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void led_test(void)
{
    while(1)
    {
        gpio_set_level(STATE_GPIO_PIN, !gpio_get_level(STATE_GPIO_PIN));
        gpio_set_level(LAN_GPIO_PIN, !gpio_get_level(LAN_GPIO_PIN));
        gpio_set_level(GPRS_GPIO_PIN, !gpio_get_level(GPRS_GPIO_PIN));
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
/******************************************  (END OF FILE) **********************************************/
