/*
*********************************************************************************************************
*    函 数 名: LWIP TCP 客户端模块
*    功能说明: tcp_client.c（从 tasks/Task/src/eth.c 拆出的平台 TCP BSD socket 连接、收发与重连管理）
*    形    参: V1.0
*    返 回 值: 非阻塞 connect 状态机、MSG_DONTWAIT 接收喂 com_rx_feed、tcp_set_send_buff 发送
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       从 eth.c 拆出全部平台 TCP socket 代码到 LWIP/tcp_client，
*                                     不再依赖 eth.c 内部状态（链路状态经 tcp_client_set_link_state 同步）
*********************************************************************************************************
*/
#include "main.h"
#include "tcp_client.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "lwip_state.h"

#define TCP_CLIENT_RECV_BUF_SIZE       (1024U)
#define TCP_CLIENT_CONNECT_TIMEOUT_MS  (4000U)
#define TCP_CLIENT_RETRY_INTERVAL_MS   (3000U)
#define TCP_CLIENT_SND_TIMEOUT_SEC     (5)

static int s_plat_sock = -1;                    /* 当前已建立的平台 TCP socket */
static int s_conn_sock = -1;                    /* 非阻塞 connect 进行中的 socket */
static uint32_t s_conn_begin_ms = 0;
static uint32_t s_next_connect_ms = 0;
static SemaphoreHandle_t s_sock_mutex = NULL;

static volatile uint8_t s_tcp_status = LWIP_TCP_NO_CONNECT;
static volatile uint8_t s_link_up = 0;          /* 由 eth 任务同步的物理链路状态 */
static char s_local_ip_str[16] = "0.0.0.0";

/*
*********************************************************************************************************
*    函 数 名: tcp_client_ensure_mutex
*    功能说明: 懒加载创建 socket 互斥量
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void tcp_client_ensure_mutex(void)
{
    if (s_sock_mutex == NULL) {
        s_sock_mutex = xSemaphoreCreateMutex();
    }
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_close_locked
*    功能说明: 关闭平台 TCP socket（调用前须已持有 s_sock_mutex）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void tcp_client_close_locked(void)
{
    if (s_plat_sock >= 0) {
        close(s_plat_sock);
        s_plat_sock = -1;
    }
    if (s_conn_sock >= 0) {
        close(s_conn_sock);
        s_conn_sock = -1;
    }
    s_tcp_status = LWIP_TCP_NO_CONNECT;
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_close
*    功能说明: 线程安全关闭平台 TCP 连接
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void tcp_client_close(void)
{
    tcp_client_ensure_mutex();
    if (s_sock_mutex && xSemaphoreTake(s_sock_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        tcp_client_close_locked();
        xSemaphoreGive(s_sock_mutex);
    }
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_request_reconnect
*    功能说明: 设置下一次允许发起 TCP connect 的时间点
*    形    参: delay_ms-延时毫秒数
*    返 回 值: 无
*********************************************************************************************************
*/
void tcp_client_request_reconnect(uint32_t delay_ms)
{
    s_next_connect_ms = (uint32_t)(esp_timer_get_time() / 1000) + delay_ms;
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_set_link_state
*    功能说明: 同步以太网线缆链路状态；断链时立即关闭平台 socket
*    形    参: up-1 有链路 0 无链路
*    返 回 值: 无
*********************************************************************************************************
*/
void tcp_client_set_link_state(uint8_t up)
{
    s_link_up = up ? 1U : 0U;
    if (!s_link_up) {
        tcp_client_close();
    }
}

uint8_t tcp_client_get_status(void)
{
    return s_tcp_status;
}

uint8_t eth_get_tcp_status(void)
{
    return s_tcp_status;
}

const char *tcp_client_get_local_ip_str(void)
{
    return s_local_ip_str;
}

const char *eth_get_local_ip_str(void)
{
    return s_local_ip_str;
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_connected_cb
*    功能说明: TCP 连接建立成功后的业务通知（LAN 灯闪烁、立即发送一次心跳、刷新升级状态）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void tcp_client_connected_cb(void)
{
    led_control_function(LD_LAN, LD_FLICKER);
    app_send_once_heart_infor();
    update_status_detection();
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_try_start_connect
*    功能说明: 向远端内网服务器发起一次非阻塞 TCP connect
*    形    参: remote-远端服务器地址参数
*    返 回 值: 无
*********************************************************************************************************
*/
static void tcp_client_try_start_connect(struct remote_ip *remote)
{
    char host[64] = {0};
    struct addrinfo hints, *res = NULL;
    char port_str[8];
    int fd = -1;
    int ret;

    if (remote == NULL || remote->inside_iporname[0] == '\0' || remote->inside_port == 0) return;
    snprintf(host, sizeof(host), "%s", (char *)remote->inside_iporname);
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)remote->inside_port);

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || res == NULL) {
        s_next_connect_ms = (uint32_t)(esp_timer_get_time() / 1000) + TCP_CLIENT_RETRY_INTERVAL_MS;
        return;
    }

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        freeaddrinfo(res);
        s_next_connect_ms = (uint32_t)(esp_timer_get_time() / 1000) + TCP_CLIENT_RETRY_INTERVAL_MS;
        return;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    ret = connect(fd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);

    if (ret == 0) {
        struct timeval snd_tv = { .tv_sec = TCP_CLIENT_SND_TIMEOUT_SEC, .tv_usec = 0 };
        (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));
        tcp_client_ensure_mutex();
        if (s_sock_mutex && xSemaphoreTake(s_sock_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
            s_plat_sock = fd;
            s_tcp_status = LWIP_TCP_CONNECT;
            xSemaphoreGive(s_sock_mutex);
            tcp_client_connected_cb();
            return;
        }
        close(fd);
        return;
    }

    if (errno == EINPROGRESS) {
        tcp_client_ensure_mutex();
        if (s_sock_mutex && xSemaphoreTake(s_sock_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
            s_conn_sock = fd;
            s_conn_begin_ms = (uint32_t)(esp_timer_get_time() / 1000);
            s_tcp_status = LWIP_TCP_INIT_CONNECT;
            xSemaphoreGive(s_sock_mutex);
            return;
        }
    }

    close(fd);
    s_next_connect_ms = (uint32_t)(esp_timer_get_time() / 1000) + TCP_CLIENT_RETRY_INTERVAL_MS;
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_poll_connecting
*    功能说明: 推进非阻塞 connect：完成握手则接管 socket，失败或超时则关闭并安排重试
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void tcp_client_poll_connecting(void)
{
    fd_set wfds;
    struct timeval tv = { .tv_sec = 0, .tv_usec = 0 };
    int fd = s_conn_sock;

    FD_ZERO(&wfds);
    FD_SET(fd, &wfds);
    int sel = select(fd + 1, NULL, &wfds, NULL, &tv);
    bool done = (sel > 0 && FD_ISSET(fd, &wfds));
    bool timeout = (((uint32_t)(esp_timer_get_time() / 1000) - s_conn_begin_ms) >= TCP_CLIENT_CONNECT_TIMEOUT_MS);

    if (!done && !timeout) return;

    if (done) {
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
            int flags = fcntl(fd, F_GETFL, 0);
            (void)fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
            struct timeval snd_tv = { .tv_sec = TCP_CLIENT_SND_TIMEOUT_SEC, .tv_usec = 0 };
            (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));

            tcp_client_ensure_mutex();
            if (s_sock_mutex && xSemaphoreTake(s_sock_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
                s_conn_sock = -1;
                s_plat_sock = fd;
                s_tcp_status = LWIP_TCP_CONNECT;
                xSemaphoreGive(s_sock_mutex);
                tcp_client_connected_cb();
                return;
            }
        }
    }

    close(fd);
    tcp_client_ensure_mutex();
    if (s_sock_mutex && xSemaphoreTake(s_sock_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
        s_conn_sock = -1;
        if (s_plat_sock < 0) s_tcp_status = LWIP_TCP_NO_CONNECT;
        xSemaphoreGive(s_sock_mutex);
    }
    s_next_connect_ms = (uint32_t)(esp_timer_get_time() / 1000) + TCP_CLIENT_RETRY_INTERVAL_MS;
}

/*
*********************************************************************************************************
*    函 数 名: tcp_client_poll
*    功能说明: TCP 客户端状态机周期处理：建连推进、已连接数据接收（喂 com_rx_feed）
*    形    参: enable-非 0 允许通信 0 关闭连接
*    返 回 值: 无
*********************************************************************************************************
*/
void tcp_client_poll(uint8_t enable)
{
    uint8_t mode = app_get_network_mode();
    bool enabled = (mode != SERVER_MODE_GPRS) && (enable != 0);

    if (!enabled || s_link_up == 0) {
        if (s_tcp_status != LWIP_TCP_NO_CONNECT || s_conn_sock >= 0) tcp_client_close();
        return;
    }

    esp_netif_ip_info_t ip_info;
    if (ethernet_get_ip(&ip_info) != ESP_OK) {
        snprintf(s_local_ip_str, sizeof(s_local_ip_str), "%s", "0.0.0.0");
        return;
    }
    uint32_t ip_u32 = ip_info.ip.addr;
    snprintf(s_local_ip_str, sizeof(s_local_ip_str), "%u.%u.%u.%u",
             (unsigned)(ip_u32 & 0xFFU), (unsigned)((ip_u32 >> 8) & 0xFFU),
             (unsigned)((ip_u32 >> 16) & 0xFFU), (unsigned)((ip_u32 >> 24) & 0xFFU));

    if (s_tcp_status == LWIP_TCP_CONNECT) {
        uint8_t rbuf[TCP_CLIENT_RECV_BUF_SIZE];
        int n = (int)recv(s_plat_sock, rbuf, sizeof(rbuf), MSG_DONTWAIT);
        if (n > 0) {
            com_rx_feed(COM_CH_TCP, rbuf, (uint16_t)n);
        } else if (n == 0) {
            tcp_client_close();
            s_next_connect_ms = (uint32_t)(esp_timer_get_time() / 1000) + TCP_CLIENT_RETRY_INTERVAL_MS;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            tcp_client_close();
            s_next_connect_ms = (uint32_t)(esp_timer_get_time() / 1000) + TCP_CLIENT_RETRY_INTERVAL_MS;
        }
        return;
    }

    if (s_conn_sock >= 0) {
        tcp_client_poll_connecting();
        return;
    }

    if ((int32_t)((uint32_t)(esp_timer_get_time() / 1000) - s_next_connect_ms) >= 0) {
        struct remote_ip *remote = (struct remote_ip *)app_get_remote_network_function();
        tcp_client_try_start_connect(remote);
    }
}

/*
*********************************************************************************************************
*    函 数 名: tcp_set_send_buff
*    功能说明: 将一帧数据经有线平台 TCP 发出，写出完成通知 SR_SENT（失败通知 SR_SEND_ERROR）
*    形    参: data-发送数据指针 len-发送长度
*    返 回 值: 无
*********************************************************************************************************
*/
void tcp_set_send_buff(uint8_t *data, uint16_t len)
{
    uint32_t off = 0;
    uint32_t begin = (uint32_t)(esp_timer_get_time() / 1000);
    bool ok = true;

    if (data == NULL || len == 0) {
        app_set_send_result_function(SR_SEND_ERROR);
        return;
    }

    tcp_client_ensure_mutex();
    if (s_sock_mutex == NULL || xSemaphoreTake(s_sock_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) {
        app_set_send_result_function(SR_SEND_ERROR);
        return;
    }

    if (s_tcp_status != LWIP_TCP_CONNECT || s_plat_sock < 0) {
        xSemaphoreGive(s_sock_mutex);
        app_set_send_result_function(SR_SEND_ERROR);
        return;
    }

    while (off < len) {
        int n = send(s_plat_sock, data + off, (size_t)(len - off), MSG_DONTWAIT);
        if (n > 0) {
            off += (uint32_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (((uint32_t)(esp_timer_get_time() / 1000) - begin) > 5000U) { ok = false; break; }
            fd_set wfds;
            struct timeval tv = { .tv_sec = 0, .tv_usec = 100000 };
            FD_ZERO(&wfds);
            FD_SET(s_plat_sock, &wfds);
            (void)select(s_plat_sock + 1, NULL, &wfds, NULL, &tv);
            continue;
        }
        ok = false;
        break;
    }

    if (!ok) {
        tcp_client_close_locked();
        s_next_connect_ms = (uint32_t)(esp_timer_get_time() / 1000) + TCP_CLIENT_RETRY_INTERVAL_MS;
    }
    xSemaphoreGive(s_sock_mutex);

    if (ok) {
        led_control_function(LD_LAN, LD_FLICKER);
        app_set_send_result_function(SR_SENT);
    } else {
        app_set_send_result_function(SR_SEND_ERROR);
    }
}

/******************************************  (END OF FILE) **********************************************/
