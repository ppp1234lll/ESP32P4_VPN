/*
*********************************************************************************************************
*    函 数 名: 定时器驱动模块
*    功能说明: bsp_timer.h
*    形    参: V1.0
*    返 回 值: 头文件
*    说    明: 基于 ESP-IDF 内置通用定时器（driver/gptimer.h）实现，定时器分辨率 1MHz（1 计数 = 1us），
*              到期自动重装载，实现周期定时；到期在中断中回调，回调内不要调用阻塞函数
*********************************************************************************************************
*/
#ifndef _BSP_TIMER_H_
#define _BSP_TIMER_H_

#include <stdint.h>

typedef void (*TIMER_CALLBACK)(void);      // 定时器到期回调函数类型

/* 供外部调用的函数声明 */
void bsp_TimerInit(uint32_t period_ms);    // 初始化并启动周期定时器，period_ms 为周期 ms（最小 1）
void bsp_TimerStart(void);                 // 启动定时器
void bsp_TimerStop(void);                  // 停止定时器
void bsp_TimerSetCallback(TIMER_CALLBACK cb); // 设置到期回调函数（中断上下文），NULL 表示不回调
uint32_t bsp_TimerGetCount(void);          // 获取到期次数
void timer_test(void);                    // 定时器测试

#endif
/******************************************  (END OF FILE) **********************************************/
