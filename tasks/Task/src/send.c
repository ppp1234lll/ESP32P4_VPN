/*
*********************************************************************************************************
*    函 数 名: 发送任务模块
*    功能说明: send.c
*    形    参: V1.1
*    返 回 值: 优先级队列 + 消息池 + 发送任务，负责报文发送与失败重试
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-23   zb/zh    建立文件头；新增 SEND_DEBUG_FRAME 开关，发送时把 ASCII 上报帧打印到调试串口
*        V1.1    2026-11-23   zb/zh    抓包完成，SEND_DEBUG_FRAME 由 1 改为 0，关闭发送帧的调试串口打印
*        V1.2    2026-12-01   zb/zh    对齐参考工程: 识别 SR_SENT、按 wait_ack 区分等确认策略、重试前清 g_sending
*        V1.3    2026-12-26   --       移植发送队列与确认管理模块，适配平台 TCP/MIP 链路
*        V1.4   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "esp_log.h"
#include "main.h"
#include "send.h"

static const char *TAG = "send";

/* TX 帧调试打印：1=把发出的 ASCII 报文打印到调试串口(USART5, 115200)；抓包结束后置 0 */
#define SEND_DEBUG_FRAME    0

/* ============================================================
 * 内部类型与常量
 * ============================================================ */

/* 发送任务通知值 */
#define SEND_NOTIFY_RESULT_MASK  0x0F  /* 结果通知（低4位存 send_result_e） */

/* 发送任务优先级（介于 APP=16 和 ETH=13 之间） */
#define SEND_TASK_PRIO  15
#define SEND_STK_SIZE   4096

/* ============================================================
 * 模块内部变量
 * ============================================================ */

static TaskHandle_t       g_send_task_handle = NULL;
static QueueHandle_t      g_high_q   = NULL;
static QueueHandle_t      g_normal_q = NULL;
static QueueSetHandle_t   g_qset     = NULL;
static send_msg_t         g_msg_pool[SEND_MSG_POOL_NUM];
static send_msg_t        *g_sending  = NULL;    /* 当前正在发送的消息 */
static portMUX_TYPE        s_pool_mux  = portMUX_INITIALIZER_UNLOCKED;

/* 发送诊断计数(由 gsm_ecm.c 的 [ECMSTAT] 汇总打印读取) */
volatile uint32_t g_send_stat_alloc_fail = 0;
volatile uint32_t g_send_stat_enq_fail  = 0;

/* ============================================================
 * 内部函数声明
 * ============================================================ */
static void send_task(void *pv);
static void send_msg_free(send_msg_t *msg);
static int  send_network_available(send_msg_t *msg);
static void send_handle_fail(send_msg_t *msg, uint8_t link_reset);
static void send_data_task_function(send_msg_t *msg);
/*
*********************************************************************************************************
*    函 数 名: send_task
*    功能说明: 发送任务主循环
*
*    工作流程：
*      1. 从队列集合中取出下一条消息（高优先出队）
*      2. 检查网络状态
*         - 网络不通：消息放回队首，等待 500ms 后重试
*      3. 调用底层发送（直接传递 msg->buf，零拷贝）
*      4. 阻塞等待发送结果通知（带超时）
*         - 成功：释放消息，处理下一条
*         - 失败/超时：handle_send_fail 决定重试或丢弃
*    形    参: pv       未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void send_task(void *pv)
{
    send_msg_t *msg = NULL;
    QueueSetMemberHandle_t active_q;
    uint32_t elapsed;
    uint32_t remain;
    TickType_t wait;
    uint32_t notify_val;

    (void)pv;

    for (;;) 
    {
        /* ---- 阶段1：取出下一条待发送消息 ---- */
        if (g_sending == NULL) 
        {
            msg = NULL;

            /* 通过队列集合选择：高优队列优先 */
            active_q = xQueueSelectFromSet(g_qset, pdMS_TO_TICKS(200));
            if (active_q != NULL) {
                xQueueReceive((QueueHandle_t)active_q, &msg, 0);
            }

            if (msg == NULL) continue;

            /* ---- 阶段2：检查网络 ---- */
            if (!send_network_available(msg)) 
            {
                /* 网络不通，放回队首 */
                QueueHandle_t q = (msg->prio == MSG_PRIO_HIGH) ? g_high_q : g_normal_q;
                xQueueSendToFront(q, &msg, 0);
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }

            /* 清掉上一条报文遗留的结果通知: 平台下发指令时各处理函数会调用
             * app_set_send_result_function(SR_OK), 若此刻没有报文在等结果, 这个通知会留到
             * 下一条报文, 让它"未发先成功" */
            (void)xTaskNotifyStateClear(NULL);

            /* ---- 阶段3：发送 ---- */
            g_sending       = msg;
            msg->send_tick  = (uint32_t)(esp_timer_get_time() / 1000);
            send_data_task_function(msg);
        }

        /* ---- 阶段4：等待发送结果 ---- */
        elapsed    = (uint32_t)(esp_timer_get_time() / 1000) - g_sending->send_tick;
        remain     = (elapsed < SEND_TIMEOUT_MS) ? (SEND_TIMEOUT_MS - elapsed) : 1;
        wait       = pdMS_TO_TICKS(remain);
        notify_val = 0;

        if (xTaskNotifyWait(0, 0xFFFFFFFF, &notify_val, wait) == pdTRUE) {
            /* 收到结果通知 */
            if ((send_result_e)notify_val == SR_SENT) {
                /* 链路层: 报文已写出。不等平台回复的报文到此完成; 设备数据继续等确认 */
                if (g_sending->wait_ack == 0) {
                    send_msg_free(g_sending);
                }
            } else if ((send_result_e)notify_val == SR_OK) {
                send_msg_free(g_sending);
            } else {
                /* SR_ERROR/SR_SEND_ERROR: 重试或丢弃, 用尽后不断链 */
                send_handle_fail(g_sending, 0);
            }
        } else {
            /* 超时: 不等确认的报文视为完成; 设备数据重发, 用尽后断链重连 */
            if (g_sending->wait_ack == 0) {
                send_msg_free(g_sending);
            } else {
                send_handle_fail(g_sending, 1);
            }
        }
    }
}

/* ============================================================
 * 公开 API
 * ============================================================ */

/*
*********************************************************************************************************
*    函 数 名: send_task_init
*    功能说明: 初始化发送模块（消息池、队列、发送任务）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void send_task_init(void)
{
    BaseType_t res;
    /* 初始化消息池 */
    memset(g_msg_pool, 0, sizeof(g_msg_pool));

    /* 创建高优队列 */
    g_high_q = xQueueCreate(SEND_HIGH_Q_DEPTH, sizeof(send_msg_t *));
    configASSERT(g_high_q != NULL);

    /* 创建普通队列 */
    g_normal_q = xQueueCreate(SEND_NORMAL_Q_DEPTH, sizeof(send_msg_t *));
    configASSERT(g_normal_q != NULL);

    /* 创建队列集合（高优先被 select） */
    g_qset = xQueueCreateSet(SEND_HIGH_Q_DEPTH + SEND_NORMAL_Q_DEPTH);
    configASSERT(g_qset != NULL);

    xQueueAddToSet(g_high_q,   g_qset);
    xQueueAddToSet(g_normal_q, g_qset);

    /* 创建发送任务 */
    res = xTaskCreate((TaskFunction_t)send_task,
                (const char *)"send_task",
                (uint16_t)SEND_STK_SIZE,
                (void *)NULL,
                (UBaseType_t)SEND_TASK_PRIO,
                (TaskHandle_t *)&g_send_task_handle);
    if (res != pdPASS)
    {
        ESP_LOGI(TAG, "send_task: xTaskCreate failed");
        g_send_task_handle = NULL;
    }
}

/*
*********************************************************************************************************
*    函 数 名: send_msg_alloc
*    功能说明: 从消息池分配一条消息
*    形    参: prio          优先级
*              cmd          命令字
*              retries      重试次数
*    返 回 值: 消息指针，NULL 表示池满
*********************************************************************************************************
*/
send_msg_t *send_msg_alloc(send_prio_t prio, uint8_t cmd,uint8_t retries)
{
    portENTER_CRITICAL(&s_pool_mux);
    for (int i = 0; i < SEND_MSG_POOL_NUM; i++) {
        if (!g_msg_pool[i].in_use) {
            send_msg_t *m = &g_msg_pool[i];
            memset(m->buf, 0, SEND_MSG_BUF_SIZE);
            m->size         = 0;
            m->cmd          = cmd;
            m->prio         = prio;
            m->retries_left = retries;
            m->send_tick    = 0;
            m->dst          = SEND_DST_AUTO;
            m->wait_ack     = 0;      /* 默认: 设备对平台的回复, 发出即完成; 心跳/上报由 app.c 置 1 */
            m->in_use       = 1;
            portEXIT_CRITICAL(&s_pool_mux);
            return m;
        }
    }
    portEXIT_CRITICAL(&s_pool_mux);
    g_send_stat_alloc_fail++;
    return NULL;
}

/*
*********************************************************************************************************
*    函 数 名: send_msg_enqueue
*    功能说明: 将已组包的消息推入发送队列
*    形    参: msg      消息指针（所有权转移给发送任务）
*    返 回 值: 0=成功  -1=队列满
*********************************************************************************************************
*/
int send_msg_enqueue(send_msg_t *msg)
{
    QueueHandle_t q;
    BaseType_t    ret;

    if (msg == NULL) return -1;

    q = (msg->prio == MSG_PRIO_HIGH) ? g_high_q : g_normal_q;
    if (q == NULL) {
        portENTER_CRITICAL(&s_pool_mux);
        msg->in_use = 0;
        portEXIT_CRITICAL(&s_pool_mux);
        return -1;
    }
    ret = xQueueSend(q, &msg, 0);
    if (ret != pdPASS)
    {
        /* 所有权未转移: 归还槽位, 否则池被逐个吃光 */
        g_send_stat_enq_fail++;
        portENTER_CRITICAL(&s_pool_mux);
        msg->in_use = 0;
        portEXIT_CRITICAL(&s_pool_mux);
        return -1;
    }

    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: send_task_notify_result
*    功能说明: 发送结果通知（由 app_set_send_result_function 调用）
*    形    参: result    发送结果（send_result_e 的值）
*    返 回 值: 无
*********************************************************************************************************
*/
void send_task_notify_result(uint8_t result)
{
    if (g_send_task_handle != NULL) {
        xTaskNotify(g_send_task_handle,
                    (uint32_t)(result & SEND_NOTIFY_RESULT_MASK),
                    eSetValueWithOverwrite);
    }
}

/* ============================================================
 * 内部函数
 * ============================================================ */

/*
*********************************************************************************************************
*    函 数 名: send_network_available
*    功能说明: 检测当前通信通道的网络是否可用
*    形    参: 无
*    返 回 值: 1=可用  0=不可用
*********************************************************************************************************
*/
static uint8_t send_msg_channel(const send_msg_t *msg)
{
    /* dst 有效则原路返回(按收到指令的通道), 否则自动探测当前在线网口 */
    if (msg != NULL && msg->dst != SEND_DST_AUTO)
        return msg->dst;

    /* 优先有线, 无线在线时降级判断 */
#ifdef WIRED_PRIORITY_CONNECTION
    if (eth_get_tcp_status() == 2)
        return 0;
    if (gsm_get_network_connect_status_function() == 1)
        return 1;
#else
    if (gsm_get_network_connect_status_function() == 1)
        return 1;
    if (eth_get_tcp_status() == 2)
        return 0;
#endif
    return 0;   /* 都不在线, 默认有线(让下层去处理超时/重连) */
}

/*******************************************************************************************************
*    函 数 名: send_network_available
*    功能说明: send_network_available（业务接口实现）
*    形    参: msg
*    返 回 值: static int
*******************************************************************************************************/
static int send_network_available(send_msg_t *msg)
{
    /* 通道: 0=LWIP/TCP, 非0=GPRS */
    if (send_msg_channel(msg) == 0) {
        return (eth_get_tcp_status() == 2);
    } else {
        return (gsm_get_network_connect_status_function() == 1);
    }
}

/*
*********************************************************************************************************
*    函 数 名: send_msg_free
*    功能说明: 释放消息回到消息池
*    形    参: msg      消息指针
*    返 回 值: 无
*********************************************************************************************************
*/
static void send_msg_free(send_msg_t *msg)
{
    portENTER_CRITICAL(&s_pool_mux);
    if (msg != NULL) {
        msg->in_use = 0;
    }
    portEXIT_CRITICAL(&s_pool_mux);
    g_sending = NULL;
}

/*
*********************************************************************************************************
*    函 数 名: handle_send_fail
*    功能说明: 处理发送失败（错误或超时）
*    形    参: msg      失败的消息
*    返 回 值: 无
*********************************************************************************************************
*/
static void send_handle_fail(send_msg_t *msg, uint8_t link_reset)
{
    if (msg == NULL) return;

    if (msg->retries_left > 0) {
        /* 还有重试次数：重新入队。必须清掉 g_sending, 否则主循环跳过取队列/重发阶段,
         * 只用剩余 1tick 再等一次, 重试次数瞬间耗尽, 报文实际只发了一遍 */
        msg->retries_left--;
        g_sending = NULL;
        send_msg_enqueue(msg);
    } else {
        /* 重试耗尽 */
        if (link_reset == 1) {
            if (send_msg_channel(msg) == 0) {
                eth_set_tcp_connect_reset();    /* 有线：复位 TCP 连接 */
            } else {
                gsm_set_network_reset_function(); /* 4G：触发网络复位 */
            }
        }
        send_msg_free(msg);
    }
}

#if (COMM_LOG_TX == 1)
/*******************************************************************************************************
*    函 数 名: comm_log_tx_frame
*    功能说明: comm_log_tx_frame（业务接口实现）
*    形    参: msg
*    返 回 值: static void
*******************************************************************************************************/
static void comm_log_tx_frame(send_msg_t *msg)
{
    uint16_t i;
    uint16_t size = msg->size;

    if((msg->buf == NULL) || (size == 0))
    {
        return;
    }

    if(msg->buf[0] == '#')
    {
        ESP_LOGI(TAG, "%.*s", (int)size, (char*)msg->buf);
    }
    else
    {
        char hex[COMM_LOG_HEX_MAX * 3 + 1];
        int off = 0;
        for(i = 0; (i < size) && (i < COMM_LOG_HEX_MAX); i++)
        {
            off += snprintf(hex + off, sizeof(hex) - off, "%02X ", (unsigned)msg->buf[i]);
        }
        ESP_LOGI(TAG, "%s", hex);
    }
}
#endif

/*
*********************************************************************************************************
*    函 数 名: send_data_task_function
*    功能说明: 发送数据
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static void send_data_task_function(send_msg_t *msg)
{
#if (SEND_DEBUG_FRAME == 1)
    /* 只打印 ASCII 报文('#' 开头)，二进制帧跳过，避免调试口输出乱码 */
    if((msg->size > 0) && (msg->buf[0] == '#'))
    {
        ESP_LOGI(TAG, "\r\n[TX %d] %s", (int)msg->size, (char*)msg->buf);
    }
#endif
#if (COMM_LOG_TX == 1)
    comm_log_tx_frame(msg);
#endif
    if(send_msg_channel(msg) == 0)
        tcp_set_send_buff(msg->buf, msg->size);
    else
        gsm_send_tcp_data(msg->buf, msg->size);
}
/******************************************  (END OF FILE) **********************************************/
