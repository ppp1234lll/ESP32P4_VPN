/*
*********************************************************************************************************
*    函 数 名: 按键驱动模块
*    功能说明: bsp_key.h
*    形    参: V1.0
*    返 回 值: 头文件
*    说    明: 3、按键
*              复位按键 S1 : GPIO2，低电平有效（R16 10K 上拉，按下接地）
*              PWR检测    : GPIO23（PWR-TST），低电平有效（R41 10K 上拉，VCC12V 存在时 Q4 导通拉低）
*              基于 ESP-IDF 官方 espressif/button 组件（iot_button）实现
*              复位按键：长按 3s 上报长按事件；连续 6 次短按上报 6 次短按事件
*              PWR检测：有 VCC12V 上报 KEY_EVENT_PWR_ON，掉电上报 KEY_EVENT_PWR_OFF
*********************************************************************************************************
*/
#ifndef _BSP_KEY_H_
#define _BSP_KEY_H_

#include "driver/gpio.h"

#define RESET_KEY_GPIO        GPIO_NUM_2                              // 复位按键 GPIO2
#define PWR_KEY_GPIO          GPIO_NUM_23                             // PWR检测 PWR-TST GPIO23

/* 参数 */
typedef enum
{
    KEY_NONE            = 0, // 无事件
    KEY_EVENT_LONG      = 1, // 长按事件
    KEY_SIX_CLICK       = 2, // 6次短按事件
    KEY_EVENT_PWR_ON    = 3, // PWR检测：VCC12V 接入（按下）
    KEY_EVENT_PWR_OFF   = 4, // PWR检测：VCC12V 断开（松开）
} KEY_EVENT;

/* 供外部调用的函数声明 */
void bsp_InitKey(void);             // 复位按键与PWR检测初始化函数
KEY_EVENT key_get_event(void);      // 获取并清除按键事件
uint8_t key_pwr_is_present(void);   // 获取PWR检测状态：1=VCC12V 存在，0=无
void key_test(void);                // 按键测试

#endif
/******************************************  (END OF FILE) **********************************************/
