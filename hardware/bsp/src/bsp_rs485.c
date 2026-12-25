/*
*********************************************************************************************************
*    函 数 名: RS485 驱动模块
*    功能说明: bsp_rs485.c
*    形    参: V1.0
*    返 回 值: RS485 收发底层
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；UART1 RS485 半双工，115200 8N1
*********************************************************************************************************
*/
#include "bsp_rs485.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

#define RS485_TEST_TX_PERIOD    (1000)  /* 测试发送周期 ms */

/*
*********************************************************************************************************
*    函 数 名: rs485_init
*    功能说明: 初始化 UART1 为 RS485 半双工模式（TX=GPIO47，RX=GPIO48，RE=GPIO52），115200 8N1
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void rs485_init(void)
{
    const uart_config_t uart_cfg = {
        .baud_rate  = RS485_BAUD_RATE,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_driver_install(RS485_UART_NUM, RS485_RX_BUF_SIZE, RS485_RX_BUF_SIZE, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(RS485_UART_NUM, &uart_cfg));
    ESP_ERROR_CHECK(uart_set_pin(RS485_UART_NUM, RS485_TX_GPIO, RS485_RX_GPIO, RS485_RE_GPIO, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_set_mode(RS485_UART_NUM, UART_MODE_RS485_HALF_DUPLEX));
}

/*
*********************************************************************************************************
*    函 数 名: rs485_send
*    功能说明: RS485 发送数据，发送完成后等待总线释放（RE 恢复低电平）再返回
*    形    参: data : 待发送数据
*               len  : 数据长度
*    返 回 值: 实际发送字节数，失败返回 -1
*********************************************************************************************************
*/
int rs485_send(const uint8_t *data, uint32_t len)
{
    int sent;

    if (data == NULL || len == 0)
    {
        return -1;
    }

    sent = uart_write_bytes(RS485_UART_NUM, data, len);
    if (sent < 0)
    {
        return -1;
    }
    /* 等待发送完成，RE 脚由驱动在发送完成中断中自动释放 */
    ESP_ERROR_CHECK(uart_wait_tx_done(RS485_UART_NUM, pdMS_TO_TICKS(1000)));

    return sent;
}

/*
*********************************************************************************************************
*    函 数 名: rs485_read
*    功能说明: RS485 接收数据
*    形    参: buf        : 接收缓冲区
*               len        : 期望读取长度
*               timeout_ms : 超时时间 ms
*    返 回 值: 实际读取字节数，超时返回 0，失败返回 -1
*********************************************************************************************************
*/
int rs485_read(uint8_t *buf, uint32_t len, uint32_t timeout_ms)
{
    int rd;

    if (buf == NULL || len == 0)
    {
        return -1;
    }

    rd = uart_read_bytes(RS485_UART_NUM, buf, len, pdMS_TO_TICKS(timeout_ms));
    return (rd < 0) ? -1 : rd;
}

/*
*********************************************************************************************************
*    函 数 名: rs485_test_task
*    功能说明: RS485 测试任务，周期发送测试帧，并打印收到的数据
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void rs485_test_task(void *arg)
{
    const char *tx = "RS485 hello\r\n";
    uint8_t rx[128];
    int len;

    (void)arg;
    while (1)
    {
        rs485_send((const uint8_t *)tx, strlen(tx));
        len = rs485_read(rx, sizeof(rx), 100);
        if (len > 0)
        {
            printf("RS485 rx %d bytes\r\n", len);
        }
        vTaskDelay(pdMS_TO_TICKS(RS485_TEST_TX_PERIOD));
    }
}

/*
*********************************************************************************************************
*    函 数 名: rs485_test
*    功能说明: 创建 RS485 测试任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void rs485_test(void)
{
    xTaskCreate(rs485_test_task, "rs485_test", 4096, NULL, 5, NULL);
}
/******************************************  (END OF FILE) **********************************************/
