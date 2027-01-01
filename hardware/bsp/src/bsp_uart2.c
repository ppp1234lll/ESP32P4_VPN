/*
*********************************************************************************************************
*    函 数 名: 控制板串口驱动模块
*    功能说明: bsp_uart2.c
*    形    参: V1.0
*    返 回 值: 与控制板通信的串口收发底层
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；UART2 115200 8N1，TX=GPIO14，RX=GPIO13
*        V1.1    2026-12-21   --       文件改名为 bsp_uart2.c，每个串口独立 c 文件
*        V1.2    2026-12-25   --       按控制板 V1.1 原理图校正收发引脚，避开 GPS 和 WDI
*        V1.3    2026-12-31   --       增加波特率与信号反相动态设置接口，便于实板链路排障
*********************************************************************************************************
*/
#include "esp_log.h"
#include "bsp_uart.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>

static const char *TAG = "bsp_uart2";

#define CTRL_UART_TEST_PERIOD_MS   (1000)  /* 测试发送周期 ms */
#define CTRL_UART_TEST_MAX_PRINT   (32)    /* 测试打印的最大字节数 */

/*
*********************************************************************************************************
*    函 数 名: ctrl_uart_init
*    功能说明: 初始化控制板串口 UART2（TX=GPIO15，RX=GPIO14），115200 8N1
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void ctrl_uart_init(void)
{
    const uart_config_t uart_cfg = {
        .baud_rate  = CTRL_UART_BAUD_RATE,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_driver_install(CTRL_UART_NUM, CTRL_UART_RX_BUF_SIZE, CTRL_UART_RX_BUF_SIZE, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(CTRL_UART_NUM, &uart_cfg));
    ESP_ERROR_CHECK(uart_set_pin(CTRL_UART_NUM, CTRL_UART_TX_GPIO, CTRL_UART_RX_GPIO,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_uart_send
*    功能说明: 向控制板发送数据
*    形    参: data : 待发送数据
*               len  : 数据长度
*    返 回 值: 实际发送字节数，失败返回 -1
*********************************************************************************************************
*/
int ctrl_uart_send(const uint8_t *data, uint32_t len)
{
    int sent;

    if (data == NULL || len == 0)
    {
        return -1;
    }

    sent = uart_write_bytes(CTRL_UART_NUM, data, len);

    return (sent < 0) ? -1 : sent;
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_uart_read
*    功能说明: 读取控制板发来的数据
*    形    参: buf        : 接收缓冲区
*               len        : 期望读取长度
*               timeout_ms : 超时时间 ms
*    返 回 值: 实际读取字节数，超时返回 0，失败返回 -1
*********************************************************************************************************
*/
int ctrl_uart_read(uint8_t *buf, uint32_t len, uint32_t timeout_ms)
{
    int rd;

    if (buf == NULL || len == 0)
    {
        return -1;
    }

    rd = uart_read_bytes(CTRL_UART_NUM, buf, len, pdMS_TO_TICKS(timeout_ms));

    return (rd < 0) ? -1 : rd;
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_uart_set_baud
*    功能说明: 动态修改控制板串口波特率（用于实板链路排障）
*    形    参: baud : 目标波特率
*    返 回 值: 0=成功；-1=失败
*********************************************************************************************************
*/
int ctrl_uart_set_baud(uint32_t baud)
{
    if (baud == 0U)
    {
        return -1;
    }
    return (uart_set_baudrate(CTRL_UART_NUM, (int)baud) == ESP_OK) ? 0 : -1;
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_uart_set_inverse
*    功能说明: 动态设置控制板串口收发信号反相（用于实板电平极性排障）
*    形    参: enable : 0=正常；1=TX/RX 同时反相
*    返 回 值: 0=成功；-1=失败
*********************************************************************************************************
*/
int ctrl_uart_set_inverse(uint8_t enable)
{
    uint32_t mask = enable ? (UART_SIGNAL_TXD_INV | UART_SIGNAL_RXD_INV) : 0U;

    return (uart_set_line_inverse(CTRL_UART_NUM, mask) == ESP_OK) ? 0 : -1;
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_uart_test_task
*    功能说明: 控制板串口测试任务：收到的数据以十六进制打印并原样回发；无数据时每秒发送一次测试字符串
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void ctrl_uart_test_task(void *arg)
{
    static const char test_tx[] = "CTRL hello\r\n";
    uint8_t rx[128];
    int len;
    int i;

    (void)arg;
    while (1)
    {
        len = ctrl_uart_read(rx, sizeof(rx), CTRL_UART_TEST_PERIOD_MS);
        if (len > 0)
        {
            char hex[CTRL_UART_TEST_MAX_PRINT * 3 + 24];
            int off = snprintf(hex, sizeof(hex), "CTRL rx %d bytes:", len);
            for (i = 0; i < len && i < CTRL_UART_TEST_MAX_PRINT; i++)
            {
                off += snprintf(hex + off, sizeof(hex) - off, " %02X", rx[i]);
            }
            ESP_LOGI(TAG, "%s", hex);
            ctrl_uart_send(rx, len);                 // 原样回发
        }
        else
        {
            ctrl_uart_send((const uint8_t *)test_tx, sizeof(test_tx) - 1);
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_uart_test
*    功能说明: 创建控制板串口测试任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void ctrl_uart_test(void)
{
    xTaskCreate(ctrl_uart_test_task, "ctrl_uart_test", 4096, NULL, 5, NULL);
}
/******************************************  (END OF FILE) **********************************************/
