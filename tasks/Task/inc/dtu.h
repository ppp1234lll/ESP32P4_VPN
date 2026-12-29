/*
*********************************************************************************************************
*    函 数 名: RS485 DTU 队列与透传接口声明
*    功能说明: dtu.h
*    形    参: V1.0
*    返 回 值: RS485 DTU 队列与透传接口声明；FreeRTOS 头文件改 v6 路径
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-26   --       RS485 DTU 队列与透传接口声明；FreeRTOS 头文件改 v6 路径
*********************************************************************************************************
*/
#ifndef _DTU_H_
#define _DTU_H_

#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/semphr.h"
#include <stdint.h>

#ifndef RS485_CONFIG_T_DEFINED
#define RS485_CONFIG_T_DEFINED
typedef struct {
    uint32_t baudrate;
    uint8_t data_bits;
    uint8_t parity;     /* 0-None, 1-Odd, 2-Even */
    float stop_bits;
} rs485_config_t;
#endif

/* 按值入队的 RS485 报文(首字节长度前缀格式由 app 层组装)，消除指针别名覆盖 */
typedef struct {
    uint16_t len;
    uint8_t data[256];
} dtu_msg_t;

#define DTU_MSG_MAX_LEN  256

extern SemaphoreHandle_t dtu_config_sem;
extern QueueHandle_t dtu_tx_q;
extern QueueHandle_t dtu_rx_q;

/* 提供给其他C文件调用的函数 */
void dtu_init_function(void);            /* 创建通信队列/信号量(幂等) */
void dtu_task_function(void);

void *dtu_get_rs485_config_function(void);
BaseType_t dtu_transmit_enqueue(uint8_t *data, uint16_t len);
void dtu_get_receive_data(uint8_t *data, uint16_t len);        /* 485端口2(透传)接收入队 */

#endif // _DTU_H_
/******************************************  (END OF FILE) **********************************************/
