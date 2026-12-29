/*
*********************************************************************************************************
*    函 数 名: RS485 驱动模块
*    功能说明: bsp_rs485.h
*    形    参: V1.0
*    返 回 值: 头文件
*    说    明: 485_RE : GPIO52（收发方向控制，DE 与 /RE 并接，高电平发送、低电平接收）
*              485_RX : GPIO48（接收）
*              485_TX : GPIO47（发送）
*              基于 ESP-IDF 内置 UART 驱动的 RS485 半双工模式实现（UART1，115200 8N1），
*              发送时由硬件自动拉高 RE 脚，发送完成后自动释放为接收态
*    修改记录 :
*        V1.0    2026-12-21   --       建立 RS485 驱动头文件（UART1，115200 8N1）
*        V1.1    2026-12-26   --       声明 rs485_reconfig 接口，配合 rs485_init 幂等化改造
*********************************************************************************************************
*/
#ifndef _BSP_RS485_H_
#define _BSP_RS485_H_

#include <stdint.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_err.h"

#define RS485_UART_NUM         UART_NUM_1                              // RS485 使用 UART1（UART0 为控制台）
#define RS485_RE_GPIO          GPIO_NUM_52                             // 485_RE  GPIO52
#define RS485_RX_GPIO          GPIO_NUM_48                             // 485_RX  GPIO48
#define RS485_TX_GPIO          GPIO_NUM_47                             // 485_TX  GPIO47
#define RS485_BAUD_RATE        (115200)                                // 波特率
#define RS485_RX_BUF_SIZE      (1024)                                  // 接收缓冲区字节数

/* 供外部调用的函数声明 */
void rs485_init(void);                                        // RS485 初始化（幂等，重复调用安全）
esp_err_t rs485_reconfig(uint32_t baudrate, uint8_t data_bits, uint8_t parity, float stop_bits); // 动态重配串口参数
int rs485_send(const uint8_t *data, uint32_t len);            // 发送数据，返回实际发送字节数
int rs485_read(uint8_t *buf, uint32_t len, uint32_t timeout_ms); // 接收数据，返回实际读取字节数
void rs485_test(void);                                         // RS485 测试

#endif
/******************************************  (END OF FILE) **********************************************/
