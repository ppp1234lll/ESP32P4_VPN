/*
*********************************************************************************************************
*    函 数 名: 看门狗驱动模块
*    功能说明: bsp_wdt.h
*    形    参: V1.0
*    返 回 值: 头文件
*    说    明: 硬件看门狗 WDI : GPIO16（MCU 第 17 脚），由 GPIO 输出脉冲喂狗
*              软件看门狗     : ESP-IDF 内置任务看门狗（esp_task_wdt），按任务监控
*              两者通过下方宏定义分别开启、关闭；需要监控的任务先调用 wdt_subscribe()，
*              再在任务循环内周期调用 wdt_feed()
*********************************************************************************************************
*/
#ifndef _BSP_WDT_H_
#define _BSP_WDT_H_

#include "driver/gpio.h"
#include "sdkconfig.h"

#define WDT_HW_ENABLE           1                                       // 硬件看门狗：1=开启，0=关闭
#define WDT_SW_ENABLE           1                                       // 软件看门狗：1=开启，0=关闭

#define WDT_HW_GPIO             GPIO_NUM_16                            // SGM706B WDI
#define WDT_HW_PULSE_US         (50)                                   // 喂狗脉冲宽度 us
#if CONFIG_ESP_TASK_WDT_INIT
#define WDT_SW_TIMEOUT_MS       (CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000) // 与 ESP-IDF 启动配置一致，默认 12 秒
#else
#define WDT_SW_TIMEOUT_MS       (12000)                                // 关闭自动初始化时由 BSP 初始化
#endif
#define WDT_SW_PANIC            1                                       // 软件看门狗超时后：1=复位，0=仅打印告警

/* 供外部调用的函数声明 */
void wdt_init(void);                                                 // 看门狗初始化
void wdt_subscribe(void);                                            // 将当前任务加入软件看门狗监控
void wdt_feed(void);                                                 // 喂狗（硬件与软件同时喂，只能喂当前任务）
void wdt_test(void);                                                 // 首次启动喂狗任务，再次调用显示状态

#endif
/******************************************  (END OF FILE) **********************************************/
