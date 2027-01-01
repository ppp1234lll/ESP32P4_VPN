/*
*********************************************************************************************************
*    函 数 名: UDP 组播模块
*    功能说明: udp_multicast.c（移植自参考工程 Middlewares/lwip/lwip_app/udp_multicast/udp_multicast.c）
*    形    参: V1.2
*    返 回 值: 按 local.multicast_ip/multicast_port 加入组播组并收发 UDP 报文
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植到 LWIP/udp_multicast：BSD socket + FreeRTOS 字节栈(4096B)，
*                                     g_lwipdev 状态改为模块内静态状态；参考 print_stroage_queue_data
*                                     未在本工程移植，改为接收回调 + 最近一包缓存接口；发送数据内部拷贝防悬空指针
*        V1.1    2026-12-28   --       修复组播目的地址 htonl 表达式多余右括号；临界区改带 portMUX_TYPE
*                                     参数的 taskENTER_CRITICAL/taskEXIT_CRITICAL（适配 ESP-IDF SMP）
*        V1.2    2026-12-31   --       使用 strlcpy 保存组播地址，确保字符串以零结尾
*********************************************************************************************************
*/
#include "main.h"
#include "esp_log.h"
#include "udp_multicast.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lwip/igmp.h"

static const char *TAG = "udp_multicast";

#define UDP_MULTICAST_PRIO          (6)
#define UDP_MULTICAST_STK_SIZE      (4096U)     /* ESP-IDF xTaskCreate 栈单位为字节 */

static portMUX_TYPE s_udp_mc_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_udp_mc_task = NULL;
static udp_multicast_t s_udp_mc_param;
static uint8_t s_udp_recv_buf[UDP_MULTICAST_RX_LEN];
static uint8_t s_udp_send_buf[UDP_MULTICAST_RX_LEN];
static volatile uint16_t s_udp_send_len = 0;
static volatile uint8_t  s_udp_send_flag = 0;
static int  s_udp_sock = -1;

static volatile uint8_t s_udp_mc_status = LWIP_UDP_NO_CONNECT;
static volatile uint8_t s_udp_mc_reset = 0;
static volatile uint8_t s_udp_mc_exit_req = 0;

static SemaphoreHandle_t s_udp_rx_mutex = NULL;
static uint8_t s_last_rx_buf[UDP_MULTICAST_RX_LEN];
static volatile uint16_t s_last_rx_len = 0;
static volatile uint8_t  s_last_rx_new = 0;
static udp_multicast_rx_cb_t s_rx_cb = NULL;

void udp_multicast_set_rx_callback(udp_multicast_rx_cb_t cb)
{
    s_rx_cb = cb;
}

uint8_t udp_multicast_get_status(void)
{
    return s_udp_mc_status;
}

uint8_t udp_multicast_is_running(void)
{
    return (s_udp_mc_task != NULL) ? 1U : 0U;
}

void udp_multicast_request_reset(void)
{
    s_udp_mc_reset = 1;
}

/*
*********************************************************************************************************
*    函 数 名: udp_multicast_join_group
*    功能说明: 绑定组播端口并加入 local.multicast_ip 指定的组播组
*    形    参: sock-UDP socket
*    返 回 值: 0-成功 <0-失败
*********************************************************************************************************
*/
static int udp_multicast_join_group(int sock)
{
    struct local_ip_t *local = (struct local_ip_t *)app_get_local_network_function();
    struct sockaddr_in local_addr;
    struct ip_mreq mreq;
    char ip_str[20] = {0};
    char mc_str[20] = {0};
    uint8_t mc_ip[4] = {0};
    uint32_t mc_port = UDP_MULTICAST_PORT;
    esp_netif_ip_info_t ip_info;

    if (local != NULL) {
        memcpy(mc_ip, local->multicast_ip, 4);
        if (local->multicast_port != 0 && local->multicast_port <= 65535U) {
            mc_port = local->multicast_port;
        }
    }
    /* 组播 IP 未配置时默认使用 239.255.255.250 仅作兜底不绑定无效组：若组播地址非法则仍绑定端口收广播 */
    int one = 1;
    (void)setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    memset(&local_addr, 0, sizeof(local_addr));
    local_addr.sin_family = AF_INET;
    local_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    local_addr.sin_port = htons((uint16_t)mc_port);
    if (bind(sock, (struct sockaddr *)&local_addr, sizeof(local_addr)) != 0) {
        ESP_LOGI(TAG, "udp_multicast bind port %lu failed", (unsigned long)mc_port);
        return -1;
    }

    /* 加入组播组：优先使用以太网当前接口 IP 作为 imr_interface */
    memset(&mreq, 0, sizeof(mreq));
    snprintf(mc_str, sizeof(mc_str), "%u.%u.%u.%u", mc_ip[0], mc_ip[1], mc_ip[2], mc_ip[3]);
    mreq.imr_multiaddr.s_addr = inet_addr(mc_str);
    if (mreq.imr_multiaddr.s_addr != INADDR_NONE && mreq.imr_multiaddr.s_addr != 0) {
        if (ethernet_get_ip(&ip_info) == ESP_OK) {
            mreq.imr_interface.s_addr = ip_info.ip.addr;
        } else if (local != NULL) {
            snprintf(ip_str, sizeof(ip_str), "%u.%u.%u.%u", local->ip[0], local->ip[1], local->ip[2], local->ip[3]);
            mreq.imr_interface.s_addr = inet_addr(ip_str);
        } else {
            mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        }
        if (setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
            ESP_LOGI(TAG, "udp_multicast IP_ADD_MEMBERSHIP %s failed", mc_str);
            return -1;
        }
    }
    (void)strlcpy(s_udp_mc_param.ip, mc_str, sizeof(s_udp_mc_param.ip));
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: udp_multicast_close_sock
*    功能说明: 关闭组播 socket
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void udp_multicast_close_sock(void)
{
    if (s_udp_sock >= 0) {
        close(s_udp_sock);
        s_udp_sock = -1;
    }
}

/*
*********************************************************************************************************
*    函 数 名: udp_multicast_thread
*    功能说明: UDP 组播收发后台任务（非阻塞 socket，50ms 轮询一次）
*    形    参: arg-未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void udp_multicast_thread(void *arg)
{
    LWIP_UNUSED_ARG(arg);

    while (1) {
        if (s_udp_mc_reset) {
            s_udp_mc_reset = 0;
            udp_multicast_close_sock();
            s_udp_mc_status = LWIP_UDP_NO_CONNECT;
            s_udp_mc_exit_req = 1;
            for (;;) {
                vTaskSuspend(NULL);
            }
        }

        if (s_udp_mc_status == LWIP_UDP_INIT_CONNECT) {
            udp_multicast_close_sock();
            s_udp_sock = socket(AF_INET, SOCK_DGRAM, 0);
            if (s_udp_sock < 0 || udp_multicast_join_group(s_udp_sock) != 0) {
                udp_multicast_close_sock();
                s_udp_mc_status = LWIP_UDP_NO_CONNECT;
                vTaskDelay(pdMS_TO_TICKS(2000));     /* 失败后 2s 由外部或下轮重试 */
            } else {
                int flags = fcntl(s_udp_sock, F_GETFL, 0);
                (void)fcntl(s_udp_sock, F_SETFL, flags | O_NONBLOCK);
                s_udp_mc_status = LWIP_UDP_CONNECT;
            }
        } else if (s_udp_mc_status == LWIP_UDP_CONNECT) {
            if (s_udp_send_flag) {
                uint8_t tmp[UDP_MULTICAST_RX_LEN];
                uint16_t len = s_udp_send_len;
                if (len > sizeof(tmp)) len = sizeof(tmp);
                memcpy(tmp, s_udp_send_buf, len);
                s_udp_send_flag = 0;
                struct sockaddr_in dst;
                memset(&dst, 0, sizeof(dst));
                dst.sin_family = AF_INET;
                dst.sin_port = htons(UDP_MULTICAST_PORT);
                struct local_ip_t *local = (struct local_ip_t *)app_get_local_network_function();
                uint16_t port = (local != NULL && local->multicast_port != 0) ?
                                (uint16_t)local->multicast_port : UDP_MULTICAST_PORT;
                dst.sin_port = htons(port);
                if (local != NULL) {
                    dst.sin_addr.s_addr = htonl(((uint32_t)local->multicast_ip[0] << 24) |
                                               ((uint32_t)local->multicast_ip[1] << 16) |
                                               ((uint32_t)local->multicast_ip[2] << 8) |
                                               (uint32_t)local->multicast_ip[3]);
                }
                (void)sendto(s_udp_sock, tmp, len, 0, (struct sockaddr *)&dst, sizeof(dst));
            }

            struct sockaddr_in src_addr;
            socklen_t src_len = sizeof(src_addr);
            int len = recvfrom(s_udp_sock, s_udp_recv_buf, sizeof(s_udp_recv_buf), 0,
                               (struct sockaddr *)&src_addr, &src_len);
            if (len > 0) {
                if (s_udp_rx_mutex == NULL) s_udp_rx_mutex = xSemaphoreCreateMutex();
                if (s_udp_rx_mutex == NULL || xSemaphoreTake(s_udp_rx_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
                    memcpy(s_last_rx_buf, s_udp_recv_buf, (size_t)len);
                    s_last_rx_len = (uint16_t)len;
                    s_last_rx_new = 1;
                    if (s_udp_rx_mutex != NULL) xSemaphoreGive(s_udp_rx_mutex);
                }
                if (s_rx_cb != NULL) {
                    char ip_str[16] = {0};
                    snprintf(ip_str, sizeof(ip_str), "%u.%u.%u.%u",
                             (unsigned)(ntohl(src_addr.sin_addr.s_addr) >> 24),
                             (unsigned)((ntohl(src_addr.sin_addr.s_addr) >> 16) & 0xFFU),
                             (unsigned)((ntohl(src_addr.sin_addr.s_addr) >> 8) & 0xFFU),
                             (unsigned)(ntohl(src_addr.sin_addr.s_addr) & 0xFFU));
                    s_rx_cb(s_udp_recv_buf, (uint16_t)len, ip_str, ntohs(src_addr.sin_port));
                }
            }
        }

        wdt_feed();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

/*
*********************************************************************************************************
*    函 数 名: udp_multicast_init
*    功能说明: 创建组播任务（已存在或未回收时不重复创建）
*    形    参: 无
*    返 回 值: 1-成功/已存在 0-创建失败或待回收
*********************************************************************************************************
*/
unsigned char udp_multicast_init(void)
{
    if (s_udp_mc_exit_req) return 0;
    if (s_udp_mc_task != NULL) return 1;

    BaseType_t res = xTaskCreate(udp_multicast_thread, "udp_multicast", UDP_MULTICAST_STK_SIZE,
                                 NULL, UDP_MULTICAST_PRIO, &s_udp_mc_task);
    if (res != pdPASS) {
        s_udp_mc_task = NULL;
        return 0;
    }
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: udp_multicast_start_function
*    功能说明: 启动 UDP 组播（置初始化状态并创建后台任务）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void udp_multicast_start_function(void)
{
    if (s_udp_mc_exit_req) return;
    s_udp_mc_reset = 0;
    if (s_udp_mc_status == LWIP_UDP_NO_CONNECT) {
        s_udp_mc_status = LWIP_UDP_INIT_CONNECT;
    }
    (void)udp_multicast_init();
}

/*
*********************************************************************************************************
*    函 数 名: udp_multicast_stop_function
*    功能说明: 请求停止 UDP 组播任务（由任务自身安全关闭 socket 后挂起，eth 任务回收）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void udp_multicast_stop_function(void)
{
    if (s_udp_mc_task == NULL) {
        udp_multicast_close_sock();
        s_udp_mc_status = LWIP_UDP_NO_CONNECT;
        return;
    }
    s_udp_mc_reset = 1;
}

/*
*********************************************************************************************************
*    函 数 名: udp_multicast_delete
*    功能说明: 回收已停到安全点的组播任务（须在非组播任务上下文调用，如 eth 任务）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void udp_multicast_delete(void)
{
    TaskHandle_t h;

    if (s_udp_mc_exit_req == 0) return;

    taskENTER_CRITICAL(&s_udp_mc_mux);
    h = s_udp_mc_task;
    s_udp_mc_task = NULL;
    s_udp_mc_exit_req = 0;
    taskEXIT_CRITICAL(&s_udp_mc_mux);

    s_udp_mc_status = LWIP_UDP_NO_CONNECT;
    if (h != NULL) vTaskDelete(h);
}

/*
*********************************************************************************************************
*    函 数 名: udp_socket_send_api
*    功能说明: 经指定 socket 发送 UDP 数据到目标 IP:port
*    形    参: sockfd-套接字 data-数据 len-长度 ip-目标 IP 字符串 port-目标端口
*    返 回 值: sendto 返回值
*********************************************************************************************************
*/
int udp_socket_send_api(int sockfd, char *data, int len, char *ip, int port)
{
    if (sockfd < 0 || data == NULL || len <= 0 || ip == NULL) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = inet_addr(ip);
    return (int)sendto(sockfd, data, len, 0, (struct sockaddr *)&addr, sizeof(addr));
}

/*
*********************************************************************************************************
*    函 数 名: udp_multicast_send_buff
*    功能说明: 缓存一帧组播发送数据，由组播后台任务发送到 local.multicast_ip:multicast_port
*    形    参: buff-数据指针 len-长度（超过 800 字节自动截断）
*    返 回 值: 无
*********************************************************************************************************
*/
void udp_multicast_send_buff(uint8_t *buff, uint16_t len)
{
    if (buff == NULL || len == 0) return;
    if (len > UDP_MULTICAST_RX_LEN) len = UDP_MULTICAST_RX_LEN;
    memcpy(s_udp_send_buf, buff, len);
    s_udp_send_len = len;
    s_udp_send_flag = 1;
}

/*
*********************************************************************************************************
*    函 数 名: udp_multicast_get_last_packet
*    功能说明: 读取最近一次收到的组播报文（读后清除“新数据”标志）
*    形    参: buf-输出缓冲区 cap-缓冲区容量
*    返 回 值: >0 报文长度 0-无新数据 -1-参数错误
*********************************************************************************************************
*/
int udp_multicast_get_last_packet(uint8_t *buf, uint16_t cap)
{
    if (buf == NULL || cap == 0) return -1;
    int out = 0;
    if (s_udp_rx_mutex != NULL && xSemaphoreTake(s_udp_rx_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return 0;
    if (s_last_rx_new) {
        uint16_t n = (s_last_rx_len <= cap) ? s_last_rx_len : cap;
        memcpy(buf, s_last_rx_buf, n);
        s_last_rx_new = 0;
        out = (int)n;
    }
    if (s_udp_rx_mutex != NULL) xSemaphoreGive(s_udp_rx_mutex);
    return out;
}

/******************************************  (END OF FILE) **********************************************/
