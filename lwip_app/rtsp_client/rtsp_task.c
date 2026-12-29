/*
*********************************************************************************************************
*    函 数 名: RTSP 摄像机检测任务
*    功能说明: rtsp_task.c（移植自参考工程 Middlewares/lwip/lwip_app/rtsp_client/rtsp_task.c）
*    形    参: V1.0
*    返 回 值: 对配置的摄像机 554 端口发送 RTSP OPTIONS，按 "200 OK" 判定在线状态
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植到 LWIP/rtsp_client：BSD socket + FreeRTOS 字节栈(4096B)，
*                                     g_lwipdev.rtsp_reset 改为模块内静态标志；摄像机上限 10 修正为本机 6；
*                                     connect 检查 SO_ERROR，恢复 rtsp_deal_recv_data("200 OK") 校验并补齐
*                                     发送/接收失败超时出口，避免坏摄像机导致 RTSP 任务卡死
*        V1.1    2026-12-28   --       rtsp_delete 临界区改带 portMUX_TYPE 参数的 taskENTER_CRITICAL/taskEXIT_CRITICAL
*                                     （适配 ESP-IDF SMP）
*********************************************************************************************************
*/
#include "main.h"
#include "rtsp_task.h"
#include "lwip_state.h"
#include "lwip/sockets.h"

#define RTSP_PRIO               (6)
#define RTSP_STK_SIZE           (4096U)             /* ESP-IDF xTaskCreate 栈单位为字节 */
#define RTSP_DEBUG              (0)
#define RTSP_PORT               (554)
#define RTSP_SCAN_INTERVAL_MS   (30000U)            /* 两轮全量扫描间隔 30s */
#define RTSP_RECV_TIMEOUT_MS    (2000U)             /* RTSP 响应等待超时 2s */
#define RTSP_STEP_DELAY_MS      (50U)

typedef struct
{
    uint8_t  rtsp_falg;     /* 线程存在标志 */
    uint8_t  ipc_next;      /* 1-一轮扫描进行中 0-等待下一轮 */
    uint8_t  ipc_idx;       /* 当前摄像机槽位(0..5) */
    uint8_t  rtsp_steps;    /* 状态机步骤 0..4 */
    char     recv[512];
    char     send[160];
    uint8_t  result;        /* 1-正常 2-无IP 0-故障 */
} rtsp_t;

static portMUX_TYPE s_rtsp_mux = portMUX_INITIALIZER_UNLOCKED;
static rtsp_t s_rtsp;
static int s_rtsp_sock = -1;
static uint32_t s_rtsp_round_end_ms = 0;
static uint32_t s_rtsp_step_ms = 0;
static volatile uint8_t s_rtsp_reset = 0;
static volatile uint8_t s_rtsp_exit_req = 0;
static TaskHandle_t s_rtsp_task = NULL;

static void rtsp_close_sock(void)
{
    if (s_rtsp_sock >= 0) {
        close(s_rtsp_sock);
        s_rtsp_sock = -1;
    }
}

/*
*********************************************************************************************************
*    函 数 名: rtsp_thread
*    功能说明: RTSP 后台检测任务：逐个摄像机执行 connect -> OPTIONS -> recv -> 状态上报
*    形    参: arg-未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void rtsp_thread(void *arg)
{
    uint8_t rtsp_ip[4] = {0};

    LWIP_UNUSED_ARG(arg);

    while (1) {
        if (s_rtsp_reset) {
            s_rtsp_reset = 0;
            rtsp_close_sock();
            s_rtsp.rtsp_steps = 0;
            s_rtsp_exit_req = 1;
            for (;;) {
                vTaskSuspend(NULL);
            }
        }

        if (s_rtsp.ipc_next == 0) {
            if (s_rtsp_round_end_ms == 0 ||
                (int32_t)(HAL_GetTick() - s_rtsp_round_end_ms) >= 0) {
                s_rtsp.ipc_idx = 0;
                s_rtsp.rtsp_steps = 0;
                s_rtsp.ipc_next = 1;
            }
        } else {
            switch (s_rtsp.rtsp_steps) {
                case 0:     /* 获取摄像机 IP */
                    if (rtsp_get_ip_function(rtsp_ip) == 0) {
                        s_rtsp.rtsp_steps = 1;
                    } else {
                        s_rtsp.result = 2;
                        s_rtsp.rtsp_steps = 9;
                    }
                    break;

                case 1:     /* 连接 RTSP 服务端口 */
                    if (rtsp_connect_server(rtsp_ip, RTSP_PORT) == 0) {
                        s_rtsp.rtsp_steps = 2;
                    } else {
                        s_rtsp.result = 0;
                        s_rtsp.rtsp_steps = 9;
                    }
                    break;

                case 2:     /* 发送 RTSP OPTIONS */
                    if (rtsp_send_method(rtsp_ip) == 0) {
                        s_rtsp_step_ms = HAL_GetTick();
                        s_rtsp.rtsp_steps = 3;
                    } else {
                        s_rtsp.result = 0;
                        s_rtsp.rtsp_steps = 9;
                    }
                    break;

                case 3: {   /* 接收 RTSP 响应（非阻塞累计超时 2s） */
                    int ret = rtsp_recv_method();
                    if (ret > 0) {
                        if (rtsp_deal_recv_data(s_rtsp.recv) == 0) s_rtsp.result = 1;
                        else s_rtsp.result = 0;
                        s_rtsp.rtsp_steps = 9;
                    } else if (ret < 0 || (HAL_GetTick() - s_rtsp_step_ms) > RTSP_RECV_TIMEOUT_MS) {
                        s_rtsp.result = 0;
                        s_rtsp.rtsp_steps = 9;
                    }
                    break;
                }

                default:    /* 收尾：关 socket、写状态、推进下一台摄像机 */
                    rtsp_close_sock();
                    if (s_rtsp.result == 1) {
                        det_set_camera_status(s_rtsp.ipc_idx, NET_STATUS_NORMAL);
                    } else if (s_rtsp.result == 2) {
                        det_set_camera_status(s_rtsp.ipc_idx, NET_STATUS_NO_IP);
                    } else {
                        det_set_camera_status(s_rtsp.ipc_idx, NET_STATUS_FAULT);
                    }
                    s_rtsp.rtsp_steps = 0;
                    s_rtsp.ipc_idx++;
                    if (s_rtsp.ipc_idx >= LWIP_ETH_MAX_CAMERAS) {
                        s_rtsp.ipc_idx = 0;
                        s_rtsp.ipc_next = 0;
                        s_rtsp_round_end_ms = HAL_GetTick() + RTSP_SCAN_INTERVAL_MS;
                    }
                    break;
            }
        }

        FeedFwdgt();
        vTaskDelay(pdMS_TO_TICKS(RTSP_STEP_DELAY_MS));
    }
}

/*
*********************************************************************************************************
*    函 数 名: rtsp_timer_function
*    功能说明: 兼容保留接口（计时已内置在 rtsp_thread，基于 HAL_GetTick）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void rtsp_timer_function(void)
{
}

/*
*********************************************************************************************************
*    函 数 名: rtsp_get_ip_function
*    功能说明: 取当前待检测槽位的摄像机 IP
*    形    参: ip-输出 4 字节 IP
*    返 回 值: 0-成功 -1-未配置或无效 -2-当前不在扫描轮中
*********************************************************************************************************
*/
int8_t rtsp_get_ip_function(uint8_t ip[4])
{
    if (ip == NULL || s_rtsp.ipc_next == 0) return -2;
    return app_get_camera_function(ip, s_rtsp.ipc_idx);
}

/*
*********************************************************************************************************
*    函 数 名: rtsp_connect_server
*    功能说明: 非阻塞连接摄像机 RTSP 端口（select 后检查 SO_ERROR）
*    形    参: ip-摄像机 IP port-端口号
*    返 回 值: 0-连接成功 其他-失败
*********************************************************************************************************
*/
int8_t rtsp_connect_server(uint8_t ip[4], int port)
{
    if (ip == NULL || port <= 0 || port > 65535) return -1;

    rtsp_close_sock();
    s_rtsp_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (s_rtsp_sock < 0) {
        s_rtsp_sock = -1;
        return -2;
    }

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons((uint16_t)port);
    server_addr.sin_addr.s_addr = htonl(((uint32_t)ip[0] << 24) | ((uint32_t)ip[1] << 16) |
                                       ((uint32_t)ip[2] << 8) | (uint32_t)ip[3]);

    int flags = fcntl(s_rtsp_sock, F_GETFL, 0);
    (void)fcntl(s_rtsp_sock, F_SETFL, flags | O_NONBLOCK);

    int8_t ret = -1;
    int c = connect(s_rtsp_sock, (struct sockaddr *)&server_addr, sizeof(server_addr));
    if (c == 0) {
        ret = 0;
    } else if (errno == EINPROGRESS) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(s_rtsp_sock, &wfds);
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
        if (select(s_rtsp_sock + 1, NULL, &wfds, NULL, &tv) == 1 && FD_ISSET(s_rtsp_sock, &wfds)) {
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            if (getsockopt(s_rtsp_sock, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                ret = 0;
            }
        }
    }

    if (ret != 0) {
        rtsp_close_sock();
    } else if (RTSP_DEBUG) {
        printf("rtsp %u.%u.%u.%u:%d connected\n", ip[0], ip[1], ip[2], ip[3], port);
    }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: rtsp_send_method
*    功能说明: 向摄像机发送 RTSP OPTIONS 请求
*    形    参: ip-摄像机 IP
*    返 回 值: 0-发送成功 -1-发送失败
*********************************************************************************************************
*/
int rtsp_send_method(uint8_t ip[4])
{
    if (s_rtsp_sock < 0 || ip == NULL) return -1;
    memset(s_rtsp.send, 0, sizeof(s_rtsp.send));
    memset(s_rtsp.recv, 0, sizeof(s_rtsp.recv));

    int len = snprintf(s_rtsp.send, sizeof(s_rtsp.send),
                       "OPTIONS rtsp://%u.%u.%u.%u:%d/ RTSP/1.0\r\nCSeq: 2\r\n"
                       "User-Agent: ESP32P4-RTSP-Check\r\n\r\n",
                       ip[0], ip[1], ip[2], ip[3], RTSP_PORT);
    if (len <= 0 || len >= (int)sizeof(s_rtsp.send)) return -1;

    int sent = send(s_rtsp_sock, s_rtsp.send, (size_t)len, 0);
    return (sent == len) ? 0 : -1;
}

/*
*********************************************************************************************************
*    函 数 名: rtsp_recv_method
*    功能说明: 非阻塞读取一次 RTSP 响应
*    形    参: 无
*    返 回 值: >0 收到字节数 0 暂无数据 -1 连接异常/对端关闭
*********************************************************************************************************
*/
int rtsp_recv_method(void)
{
    if (s_rtsp_sock < 0) return -1;
    int n = (int)recv(s_rtsp_sock, s_rtsp.recv, sizeof(s_rtsp.recv) - 1, MSG_DONTWAIT);
    if (n > 0) {
        s_rtsp.recv[n] = '\0';
        return n;
    }
    if (n == 0) return -1;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: rtsp_deal_recv_data
*    功能说明: 解析 RTSP 响应是否包含 200 OK
*    形    参: data-响应文本
*    返 回 值: 0-包含 200 OK -1-未匹配
*********************************************************************************************************
*/
int rtsp_deal_recv_data(char *data)
{
    if (data == NULL) return -1;
    return (strstr(data, "200 OK") != NULL) ? 0 : -1;
}

uint8_t rtsp_thread_is_running(void)
{
    return (s_rtsp_task != NULL && s_rtsp_exit_req == 0) ? 1U : 0U;
}

/*
*********************************************************************************************************
*    函 数 名: rtsp_thread_init
*    功能说明: 创建 RTSP 检测任务（内部初始化任务状态）
*    形    参: 无
*    返 回 值: 0-成功或已存在 1-失败或待回收
*********************************************************************************************************
*/
static unsigned char rtsp_thread_init(void)
{
    if (s_rtsp_exit_req) return 1;
    if (s_rtsp_task != NULL) return 1;

    s_rtsp_reset = 0;
    s_rtsp.rtsp_steps = 0;
    s_rtsp.ipc_idx = 0;
    s_rtsp.ipc_next = 1;
    s_rtsp_round_end_ms = 0;

    BaseType_t res = xTaskCreate(rtsp_thread, "rtsp_thread", RTSP_STK_SIZE,
                                 NULL, RTSP_PRIO, &s_rtsp_task);
    if (res != pdPASS) {
        s_rtsp_task = NULL;
        return 1;
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: rtsp_thread_start
*    功能说明: 启动 RTSP 检测线程（幂等）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void rtsp_thread_start(void)
{
    if (s_rtsp.rtsp_falg == 0) {
        if (rtsp_thread_init() == 0) s_rtsp.rtsp_falg = 1;
    }
}

/*
*********************************************************************************************************
*    函 数 名: rtsp_thread_stop
*    功能说明: 请求停止 RTSP 线程（任务安全退出后由 rtsp_delete 回收）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void rtsp_thread_stop(void)
{
    if (s_rtsp_task == NULL) {
        s_rtsp.rtsp_falg = 0;
        return;
    }
    if (s_rtsp.rtsp_falg == 1) {
        s_rtsp.rtsp_falg = 0;
        s_rtsp_reset = 1;
    }
}

/*
*********************************************************************************************************
*    函 数 名: rtsp_delete
*    功能说明: 回收已挂起的 RTSP 任务栈与 TCB（须由 eth 等其他任务调用）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void rtsp_delete(void)
{
    TaskHandle_t h;

    if (s_rtsp_exit_req == 0) return;

    taskENTER_CRITICAL(&s_rtsp_mux);
    h = s_rtsp_task;
    s_rtsp_task = NULL;
    s_rtsp_exit_req = 0;
    taskEXIT_CRITICAL(&s_rtsp_mux);

    s_rtsp.rtsp_falg = 0;
    if (h != NULL) vTaskDelete(h);
}

/******************************************  (END OF FILE) **********************************************/
