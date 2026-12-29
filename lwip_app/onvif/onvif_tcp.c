/*
*********************************************************************************************************
*    函 数 名: ONVIF TCP HTTP 客户端任务
*    功能说明: onvif_tcp.c（移植自参考工程 onvif_tcp.c：对搜索到的摄像机进行 ONVIF TCP OSD 标注查询）
*    形    参: V1.0
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植到 LWIP/onvif：g_lwipdev.onvif_tcp_* 改模块内静态状态；栈改 8192 字节；
*                                     去掉与 biz_sys.h 冲突的 Ascii2Hex；修复参考 tcp_http_test 栈越界、
*                                     connectTimeOut 后 socket 保持非阻塞导致 recv 立即失败、循环内 close 未置 -1 问题
*        V1.1    2026-12-28   --       onvif_tcp_delete 临界区改带 portMUX_TYPE 参数的
*                                     taskENTER_CRITICAL/taskEXIT_CRITICAL（适配 ESP-IDF SMP）
*********************************************************************************************************
*/
#include "main.h"
#include "onvif_tcp.h"
#include "lwip/sockets.h"

#define ONVIF_DEBUG             0
#define ONVIF_TCP_PRIO          9
#define ONVIF_TCP_STK_SIZE      8192U           /* ESP-IDF xTaskCreate 栈单位为字节 */
#define ONVIF_HTTP_PORT         80

static portMUX_TYPE s_onvif_tcp_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t OnvifTcp_Task_Handler = NULL;
static volatile uint8_t s_onvif_tcp_exit_req = 0;
static volatile uint8_t s_onvif_tcp_reset = 0;
static volatile uint8_t s_onvif_tcp_state = LWIP_TCP_NO_CONNECT;

static int onvif_tcp_sockt = -1;
onvif_tcp_t sg_onvif_tcp;

static void onvif_tcp_close_sock(void)
{
    if (onvif_tcp_sockt >= 0) {
        close(onvif_tcp_sockt);
        onvif_tcp_sockt = -1;
    }
}

static void onvif_tcp_query_all_osd(void)
{
    char onvif_ipbuf[24] = {0};
    IPC_Info_t *sg_ipc_t = onvif_get_ipc_param();
    uint8_t total = (sg_ipc_t->ipc_num > IPC_NUM_MAX) ? IPC_NUM_MAX : sg_ipc_t->ipc_num;

    for (uint8_t c_id = 0; c_id < total; c_id++) {
        if (s_onvif_tcp_reset) break;
        snprintf(onvif_ipbuf, sizeof(onvif_ipbuf), "%u.%u.%u.%u",
                 sg_ipc_t->ipc_param[c_id].ip[0], sg_ipc_t->ipc_param[c_id].ip[1],
                 sg_ipc_t->ipc_param[c_id].ip[2], sg_ipc_t->ipc_param[c_id].ip[3]);

        memset(&osd_params, 0, sizeof(Onvif_OSD_Param_t));
        onvif_tcp_close_sock();
        if (onvif_tcp_link_carema(onvif_tcp_sockt, onvif_ipbuf, ONVIF_HTTP_PORT) == 0) {
            if (ONVIF_IPC_OSD_API(onvif_tcp_sockt, onvif_ipbuf, ONVIF_HTTP_PORT,
                                  sg_ipc_t->ipc_param[c_id].brand) < 0 && ONVIF_DEBUG) {
                printf("ONVIF_IPC_OSD_API error %s\n", onvif_ipbuf);
            }
        }
        snprintf(sg_ipc_t->ipc_param[c_id].osd, sizeof(sg_ipc_t->ipc_param[c_id].osd),
                 "%s", osd_params.name);
        onvif_tcp_close_sock();
        FeedFwdgt();
    }
    sg_onvif_tcp.status = 2;    /* 查询完成 */
}

/*
*********************************************************************************************************
*    函 数 名: onvif_tcp_thread
*    功能说明: ONVIF TCP 查询后台任务
*    形    参: arg-未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void onvif_tcp_thread(void *arg)
{
    LWIP_UNUSED_ARG(arg);
    memset(&sg_ipc_param, 0, sizeof(IPC_Param_t));

    while (1) {
        if (s_onvif_tcp_reset) {
            s_onvif_tcp_reset = 0;
            onvif_tcp_close_sock();
            sg_onvif_tcp.tcp_status = 0;
            sg_onvif_tcp.status = 0;
            s_onvif_tcp_state = LWIP_TCP_NO_CONNECT;
            s_onvif_tcp_exit_req = 1;
            for (;;) {
                vTaskSuspend(NULL);
            }
        }

        if (s_onvif_tcp_state == LWIP_TCP_INIT_CONNECT) {
            s_onvif_tcp_state = LWIP_TCP_CONNECT;
            sg_onvif_tcp.status = 1;
        } else if (s_onvif_tcp_state == LWIP_TCP_CONNECT) {
            if (sg_onvif_tcp.status == 1) {
                onvif_tcp_query_all_osd();
            }
        }

        FeedFwdgt();
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}

unsigned char onvif_tcp_client_init(void)
{
    if (s_onvif_tcp_exit_req) return 0;
    if (OnvifTcp_Task_Handler != NULL) return pdPASS;

    BaseType_t res = xTaskCreate(onvif_tcp_thread, "onvif_tcp_thread", ONVIF_TCP_STK_SIZE,
                                 NULL, ONVIF_TCP_PRIO, &OnvifTcp_Task_Handler);
    if (res != pdPASS) {
        OnvifTcp_Task_Handler = NULL;
        s_onvif_tcp_state = LWIP_TCP_NO_CONNECT;
        return 0;
    }
    return pdPASS;
}

void onvif_tcp_client_start(void)
{
    if (s_onvif_tcp_exit_req) return;
    s_onvif_tcp_reset = 0;
    s_onvif_tcp_state = LWIP_TCP_INIT_CONNECT;
    sg_onvif_tcp.status = 1;
    (void)onvif_tcp_client_init();
}

void onvif_tcp_client_stop(void)
{
    onvif_tcp_request_reset();
}

void onvif_tcp_request_reset(void)
{
    if (OnvifTcp_Task_Handler != NULL) s_onvif_tcp_reset = 1;
    else {
        onvif_tcp_close_sock();
        s_onvif_tcp_state = LWIP_TCP_NO_CONNECT;
        sg_onvif_tcp.status = 0;
    }
}

void onvif_tcp_delete(void)
{
    TaskHandle_t h;

    if (s_onvif_tcp_exit_req == 0) return;

    taskENTER_CRITICAL(&s_onvif_tcp_mux);
    h = OnvifTcp_Task_Handler;
    OnvifTcp_Task_Handler = NULL;
    s_onvif_tcp_exit_req = 0;
    taskEXIT_CRITICAL(&s_onvif_tcp_mux);

    s_onvif_tcp_state = LWIP_TCP_NO_CONNECT;
    s_onvif_tcp_reset = 0;
    sg_onvif_tcp.tcp_status = 0;
    sg_onvif_tcp.status = 0;
    if (h != NULL) vTaskDelete(h);
}

uint8_t onvif_tcp_get_state(void)
{
    return s_onvif_tcp_state;
}

uint8_t onvif_tcp_is_running(void)
{
    return (OnvifTcp_Task_Handler != NULL && s_onvif_tcp_exit_req == 0) ? 1U : 0U;
}

/*
*********************************************************************************************************
*    函 数 名: connectTimeOut
*    功能说明: 非阻塞 TCP connect 并带毫秒超时
*    形    参: sock_t-套接字 sock_addr-目标地址 timeout-超时(ms)
*    返 回 值: 0-成功 其他-失败
*********************************************************************************************************
*/
int connectTimeOut(int sock_t, struct sockaddr *sock_addr, int timeout)
{
    int flags = fcntl(sock_t, F_GETFL, 0);
    (void)fcntl(sock_t, F_SETFL, flags | O_NONBLOCK);

    int ret = connect(sock_t, sock_addr, sizeof(struct sockaddr_in));
    if (ret == 0) {
        (void)fcntl(sock_t, F_SETFL, flags & ~O_NONBLOCK);
        return 0;
    }
    if (errno != EINPROGRESS) return -1;

    fd_set set;
    struct timeval tv;
    FD_ZERO(&set);
    FD_SET(sock_t, &set);
    tv.tv_sec = timeout / 1000;
    tv.tv_usec = (timeout % 1000) * 1000;

    ret = select(sock_t + 1, NULL, &set, NULL, &tv);
    if (ret > 0 && FD_ISSET(sock_t, &set)) {
        int error = 0;
        socklen_t len = sizeof(error);
        if (getsockopt(sock_t, SOL_SOCKET, SO_ERROR, &error, &len) == 0 && error == 0) {
            (void)fcntl(sock_t, F_SETFL, flags & ~O_NONBLOCK);
            return 0;
        }
    }
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: onvif_tcp_link_carema
*    功能说明: 建立到摄像机的 TCP 连接（恢复阻塞模式并设置收发超时）
*    形    参: sockt-兼容保留参数(未使用) ip-摄像机 IP port-HTTP 端口
*    返 回 值: 0-成功 <0-失败
*********************************************************************************************************
*/
int onvif_tcp_link_carema(int sockt, char *ip, int port)
{
    LWIP_UNUSED_ARG(sockt);
    struct sockaddr_in server_addr;
    int value = 1;

    onvif_tcp_close_sock();
    onvif_tcp_sockt = socket(AF_INET, SOCK_STREAM, 0);
    if (onvif_tcp_sockt < 0) {
        onvif_tcp_sockt = -1;
        return -1;
    }

    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = inet_addr(ip);
    server_addr.sin_port = htons((uint16_t)port);
    (void)setsockopt(onvif_tcp_sockt, SOL_SOCKET, SO_BROADCAST, &value, sizeof(value));

    if (connectTimeOut(onvif_tcp_sockt, (struct sockaddr *)&server_addr, 500) != 0) {
        onvif_tcp_close_sock();
        return -1;
    }

    /* connectTimeOut 内部使用非阻塞，成功后恢复阻塞并设置超时，保证 onvif_send/recv 正常收发 */
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    (void)setsockopt(onvif_tcp_sockt, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(onvif_tcp_sockt, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return 0;
}

int8_t onvif_tcp_get_ipc_read_status(void)
{
    return sg_onvif_tcp.status;
}

void onvif_get_ipc_ip_str(char *buff)
{
    uint8_t ip[4] = {0};
    uint8_t num = (uint8_t)app_get_camera_num_function();
    if (buff == NULL) return;
    if (app_get_camera_function(ip, num) == 0) {
        sprintf(buff, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    } else {
        buff[0] = '\0';
    }
}

int onvif_get_ipc_port_str(void)
{
    uint8_t num = (uint8_t)app_get_camera_num_function();
    return app_get_camera_port_function(num);
}

uint8_t onvif_get_ipc_net_status(void)
{
    uint8_t num = (uint8_t)app_get_camera_num_function();
    return com_report_get_camera_status(num);
}

int tcp_http_test(int sockfd)
{
    const char *send_data = "GET / HTTP/1.1\r\n\r\n";
    char rcvData[512] = {0};
    (void)send(sockfd, send_data, (int)strlen(send_data), 0);
    int len = (int)recv(sockfd, rcvData, sizeof(rcvData) - 1, 0);
    if (len > 0) {
        rcvData[len] = '\0';
        if (ONVIF_DEBUG) printf("%s\r\n", rcvData);
    }
    return len;
}

void set_ipc_device_cmd(uint8_t cmd) { sg_onvif_tcp.cmd = cmd; }
void set_ipc_read_status(uint8_t dat) { sg_onvif_tcp.status = (int8_t)dat; }
int8_t get_ipc_read_status(void) { return sg_onvif_tcp.status; }
void onvif_get_ipc_info_end(void) { sg_onvif_tcp.status = 2; }
void onvif_set_ipc_info_start(void) { sg_onvif_tcp.status = 1; }
void onvif_tcp_suspend(void) { s_onvif_tcp_state = LWIP_TCP_NO_CONNECT; }
void onvif_tcp_resum(void) { s_onvif_tcp_state = LWIP_TCP_CONNECT; }

/******************************************  (END OF FILE) **********************************************/
