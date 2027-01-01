/*
*********************************************************************************************************
*    函 数 名: RS485 透传任务与队列接口
*    功能说明: dtu.c
*    形    参: V1.3
*    返 回 值: 队列/信号量管理、串口参数动态重配、RS485 收发轮询与透传报文入队
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh    初始
*        V1.2    2026-11-23   zb/zh    485 单端口后透传收发统一走端口1
*        V1.3    2026-12-26   --       移植 ESP32-P4：dtu_tx_q/dtu_rx_q 改为按值 dtu_msg_t 队列，
*                                      消除指针别名覆盖；底层改用 bsp_rs485(rs485_reconfig/rs485_send/rs485_read)
*        V1.4   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*********************************************************************************************************
*/
#include "main.h"
#include "dtu.h"

/* 全局 RS485 配置变量（默认 9600 8N1） */
static rs485_config_t g_rs485_config = {
    DEFALUT_RS485_BAUDRATE,
    DEFALUT_RS485_WORD_BITS,
    DEFALUT_RS485_PARITY_BITS,
    DEFALUT_RS485_STOP_BITS
};

#define DTU_TX_QUEUE_DEPTH      (4U)
#define DTU_RX_QUEUE_DEPTH      (8U)
#define DTU_RX_FRAME_GAP_MS     (20U)      /* RS485 帧间空闲判定时间(ms) */

QueueHandle_t dtu_tx_q = NULL;             /* 发送队列句柄(元素 dtu_msg_t) */
QueueHandle_t dtu_rx_q = NULL;             /* 接收队列句柄(元素 dtu_msg_t) */
SemaphoreHandle_t dtu_config_sem = NULL;    /* 配置更新信号量 */

/*
*********************************************************************************************************
*    函 数 名: dtu_init_function
*    功能说明: 创建 RS485 通信所需的队列与配置信号量(幂等)
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void dtu_init_function(void)
{
    if (dtu_config_sem == NULL) {
        dtu_config_sem = xSemaphoreCreateBinary();
    }
    if (dtu_tx_q == NULL) {
        dtu_tx_q = xQueueCreate(DTU_TX_QUEUE_DEPTH, sizeof(dtu_msg_t));
        configASSERT(dtu_tx_q != NULL);
    }
    if (dtu_rx_q == NULL) {
        dtu_rx_q = xQueueCreate(DTU_RX_QUEUE_DEPTH, sizeof(dtu_msg_t));
        configASSERT(dtu_rx_q != NULL);
    }
}

/*
*********************************************************************************************************
*    函 数 名: dtu_apply_config
*    功能说明: 按当前 g_rs485_config 重新配置 RS485 串口参数
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void dtu_apply_config(void)
{
    if (rs485_reconfig(g_rs485_config.baudrate, g_rs485_config.data_bits,
                       g_rs485_config.parity, g_rs485_config.stop_bits) != ESP_OK) {
        ESP_LOGW("dtu", "RS485 reconfig failed: baud=%lu", (unsigned long)g_rs485_config.baudrate);
    }
}

/*
*********************************************************************************************************
*    函 数 名: dtu_task_function
*    功能说明: RS485 透传任务：应用参数变更、发送 dtu_tx_q 报文、读取串口并封装进 dtu_rx_q
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void dtu_task_function(void)
{
    dtu_msg_t tx_msg;
    uint8_t rx_buf[DTU_MSG_MAX_LEN];
    uint16_t rx_len = 0;
    uint32_t last_rx_tick = 0;

    dtu_init_function();
    save_read_rs485_param_function(&g_rs485_config);
    rs485_init();
    dtu_apply_config();

    while (1) {
        /* 1. 参数更新请求 */
        if (dtu_config_sem != NULL && xSemaphoreTake(dtu_config_sem, 0) == pdTRUE) {
            dtu_apply_config();
        }

        /* 2. 平台下发的透传发送数据 */
#if (configUSE_RS485_TRANSPARENT == 1)
        if (xQueueReceive(dtu_tx_q, &tx_msg, 0) == pdTRUE) {
            if (tx_msg.len > 0U && tx_msg.len <= DTU_MSG_MAX_LEN) {
                (void)rs485_send(tx_msg.data, tx_msg.len);
            }
        }
#endif

        /* 3. 读取串口接收数据，空闲超时后作为一帧入队 */
        int n = rs485_read(rx_buf + rx_len, (uint32_t)(sizeof(rx_buf) - rx_len), 10);
        if (n > 0) {
            rx_len = (uint16_t)(rx_len + (uint16_t)n);
            last_rx_tick = (uint32_t)(esp_timer_get_time() / 1000);
        }
        if (rx_len > 0U) {
            uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
            if (rx_len >= sizeof(rx_buf) || (now - last_rx_tick) >= DTU_RX_FRAME_GAP_MS) {
#if (configUSE_RS485_TRANSPARENT == 1)
                dtu_get_receive_data(rx_buf, rx_len);
#endif
                rx_len = 0;
            }
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: dtu_get_rs485_config_function
*    功能说明: 获取当前 RS485 串口配置结构指针
*    形    参: 无
*    返 回 值: rs485_config_t 指针
*********************************************************************************************************
*/
void *dtu_get_rs485_config_function(void)
{
    return &g_rs485_config;
}

/*
*********************************************************************************************************
*    函 数 名: dtu_transmit_enqueue
*    功能说明: 将待发送 RS485 数据按值拷入发送队列
*    形    参: data 数据指针, len 数据长度
*    返 回 值: pdTRUE 入队成功, pdFALSE 队列满或参数非法
*********************************************************************************************************
*/
BaseType_t dtu_transmit_enqueue(uint8_t *data, uint16_t len)
{
    dtu_msg_t msg;

    if (data == NULL || len == 0U || len > DTU_MSG_MAX_LEN) {
        return pdFALSE;
    }
    if (dtu_tx_q == NULL) {
        dtu_init_function();
    }
    if (dtu_tx_q == NULL) {
        return pdFALSE;
    }

    memset(&msg, 0, sizeof(msg));
    msg.len = len;
    memcpy(msg.data, data, len);
    return xQueueSend(dtu_tx_q, &msg, 0);
}

/*
*********************************************************************************************************
*    函 数 名: dtu_get_receive_data
*    功能说明: 将 RS485 接收数据按值封装入 dtu_rx_q(供 app 层透传上报)
*    形    参: data 数据指针, len 数据长度
*    返 回 值: 无
*********************************************************************************************************
*/
void dtu_get_receive_data(uint8_t *data, uint16_t len)
{
#if (configUSE_RS485_TRANSPARENT == 1)
    dtu_msg_t msg;

    if (data == NULL || len == 0U || len > 255U) {
        return;
    }
    if (dtu_rx_q == NULL) {
        return;
    }
    memset(&msg, 0, sizeof(msg));
    msg.len = len;
    memcpy(msg.data, data, len);
    (void)xQueueSend(dtu_rx_q, &msg, 0);
#else
    (void)data;
    (void)len;
#endif
}

/******************************************  (END OF FILE) **********************************************/
