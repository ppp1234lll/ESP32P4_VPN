/*
*********************************************************************************************************
*    函 数 名: 控制板串口驱动模块
*    功能说明: bsp_uart.h
*    形    参: V1.0
*    返 回 值: 头文件
*    说    明: 控制板通信串口（原理图网络名 UART1），基于 ESP-IDF 内置 UART 驱动实现
*              原理图：UART1_TX（第 16 脚）= GPIO15，UART1_RX（第 15 脚）= GPIO14
*              说明：ESP 的 UART0 已用作控制台、UART1 已用作 RS485，本串口使用 UART2
*********************************************************************************************************
*/
#ifndef _BSP_UART_H_
#define _BSP_UART_H_

#include <stdint.h>
#include "driver/gpio.h"
#include "driver/uart.h"

#define CTRL_UART_NUM           UART_NUM_2                              // 控制板串口使用 UART2
#define CTRL_UART_TX_GPIO       GPIO_NUM_15                             // UART1_TX
#define CTRL_UART_RX_GPIO       GPIO_NUM_14                             // UART1_RX
#define CTRL_UART_BAUD_RATE     (115200)                                // 波特率
#define CTRL_UART_RX_BUF_SIZE   (1024)                                  // 接收缓冲区字节数

/* 供外部调用的函数声明 */
void ctrl_uart_init(void);                                       // 控制板串口初始化
int ctrl_uart_send(const uint8_t *data, uint32_t len);            // 发送数据，返回实际发送字节数
int ctrl_uart_read(uint8_t *buf, uint32_t len, uint32_t timeout_ms); // 接收数据，返回实际读取字节数
int ctrl_uart_set_baud(uint32_t baud);                           // 动态修改控制板串口波特率
int ctrl_uart_set_inverse(uint8_t enable);                       // 动态设置收发信号反相（0=正常 1=反相）
void ctrl_uart_test(void);                                        // 控制板串口测试（收到的数据原样回发并打印）

#endif
/******************************************  (END OF FILE) **********************************************/
