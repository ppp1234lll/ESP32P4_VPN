/*
*********************************************************************************************************
*    函 数 名: 日志文件上传核心与有线/4G HTTP 传输层
*    功能说明: upload.c（合并参考工程 upload.c / upload_lwip.c / upload_gsm.c 并适配 ESP32-P4）
*    形    参: V1.2
*    返 回 值: 上传参数管理、注入 upload_http.c 的有线 BSD socket / 4G MIP 传输回调与后台任务
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-23   zb/zh    参考工程初始版本
*        V1.2    2026-12-26   --       移植 ESP32-P4：合并 upload/upload_lwip/upload_gsm；
*                                      有线改 BSD socket，4G 改 ml353 MIP(AT Socket) link 3
*        V1.3   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*        V1.4   2026-12-29   --       4G 通道改走 PPP+socket：ml353 处于 PPP 数据态时跳过 CGACT 兜底激活，
*                                     日志上传复用在线 PPP 开 socket（link 3）
*********************************************************************************************************
*/
#include "main.h"

static portMUX_TYPE s_upload_mux = portMUX_INITIALIZER_UNLOCKED;
#include "upload.h"
#include "upload_http.h"
#include "lwip/tcp.h"

#define UPLOAD_LWIP_TASK_PRIO       (9U)
#define UPLOAD_LWIP_TASK_STK        (8192U)
#define UPLOAD_GSM_TASK_PRIO        (9U)
#define UPLOAD_GSM_TASK_STK         (8192U)

static upload_param_t sg_uploadparam_t =
{
    .ip = {DEFALUT_UPLOAD_IP0, DEFALUT_UPLOAD_IP1, DEFALUT_UPLOAD_IP2, DEFALUT_UPLOAD_IP3},
    .port = DEFALUT_UPLOAD_PORT,
    .url = UPLOAD_DEFAULT_URL,
};

static TaskHandle_t s_upload_lwip_task = NULL;
static volatile uint8_t s_upload_lwip_exit_req = 0;
static TaskHandle_t s_upload_gsm_task = NULL;
static volatile uint8_t s_upload_gsm_exit_req = 0;

/* ======================== 上传参数管理 ======================== */

void upload_set_upload_addr(void)
{
    struct upload_addr *cfg = (struct upload_addr *)app_get_http_upload_function();
    if (cfg == NULL) return;
    memcpy(sg_uploadparam_t.ip, cfg->ip, 4);
    sg_uploadparam_t.port = cfg->port;
}

/*******************************************************************************************************
*    函 数 名: upload_set_upload_mode
*    功能说明: upload_set_upload_mode（业务接口实现）
*    形    参: mode
*    返 回 值: void
*******************************************************************************************************/
void upload_set_upload_mode(uint8_t mode)
{
    sg_uploadparam_t.mode = mode;
}

/*******************************************************************************************************
*    函 数 名: upload_get_mode_function
*    功能说明: upload_get_mode_function（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t upload_get_mode_function(void)
{
    return sg_uploadparam_t.mode;
}

void *upload_get_infor_function(void)
{
    return &sg_uploadparam_t;
}


/* ======================== 有线日志上传 BSD socket 传输层 ======================== */

static int s_upload_lwip_sock = -1;

/*******************************************************************************************************
*    函 数 名: upload_lwip_transport_close_sock
*    功能说明: upload_lwip_transport_close_sock（业务接口实现）
*    形    参: 无
*    返 回 值: static int
*******************************************************************************************************/
static int upload_lwip_transport_close_sock(void)
{
    if (s_upload_lwip_sock >= 0) {
        close(s_upload_lwip_sock);
        s_upload_lwip_sock = -1;
    }
    return 0;
}

/*******************************************************************************************************
*    函 数 名: upload_lwip_transport_connect
*    功能说明: upload_lwip_transport_connect（业务接口实现）
*    形    参: host、port
*    返 回 值: static int
*******************************************************************************************************/
static int upload_lwip_transport_connect(const char *host, uint16_t port)
{
    struct addrinfo hints, *res = NULL;
    char port_str[8];

    if (host == NULL || *host == '\0') return -1;
    upload_lwip_transport_close_sock();

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    for (uint8_t retry = 0; retry < 3U; retry++) {
        if (getaddrinfo(host, port_str, &hints, &res) != 0 || res == NULL) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) {
            struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
            (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            if (connect(fd, res->ai_addr, res->ai_addrlen) == 0) {
                freeaddrinfo(res);
                s_upload_lwip_sock = fd;
                return 0;
            }
            close(fd);
        }
        freeaddrinfo(res);
        res = NULL;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return -1;
}

/*******************************************************************************************************
*    函 数 名: upload_lwip_transport_send
*    功能说明: upload_lwip_transport_send（业务接口实现）
*    形    参: data、len
*    返 回 值: static int
*******************************************************************************************************/
static int upload_lwip_transport_send(const uint8_t *data, uint32_t len)
{
    uint32_t off = 0;
    if (s_upload_lwip_sock < 0 || (data == NULL && len > 0)) return -1;
    while (off < len) {
        int n = send(s_upload_lwip_sock, data + off, (size_t)(len - off), 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        off += (uint32_t)n;
    }
    return 0;
}

/*******************************************************************************************************
*    函 数 名: upload_lwip_transport_recv
*    功能说明: upload_lwip_transport_recv（业务接口实现）
*    形    参: out_recv_size
*    返 回 值: static int
*******************************************************************************************************/
static int upload_lwip_transport_recv(int *out_recv_size)
{
    uint8_t buf[1024];
    int n;

    if (out_recv_size != NULL) *out_recv_size = 0;
    if (s_upload_lwip_sock < 0) return -1;

    n = (int)recv(s_upload_lwip_sock, buf, sizeof(buf), 0);
    if (n > 0) {
        if (upload_http_save_response(buf, n) != 0) return -1;
        if (out_recv_size != NULL) *out_recv_size = n;
        return 0;
    }
    if (n == 0) return -3;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT || errno == EINTR) return 0;
    return -3;
}

/*******************************************************************************************************
*    函 数 名: upload_lwip_transport_close
*    功能说明: upload_lwip_transport_close（业务接口实现）
*    形    参: 无
*    返 回 值: static void
*******************************************************************************************************/
static void upload_lwip_transport_close(void)
{
    (void)upload_lwip_transport_close_sock();
}

static const upload_http_transport_t s_upload_lwip_transport =
{
    upload_lwip_transport_connect,
    upload_lwip_transport_send,
    upload_lwip_transport_recv,
    upload_lwip_transport_close,
};

/*******************************************************************************************************
*    函 数 名: upload_lwip_file_function
*    功能说明: upload_lwip_file_function（业务接口实现）
*    形    参: 无
*    返 回 值: static int8_t
*******************************************************************************************************/
static int8_t upload_lwip_file_function(void)
{
    log_upload_bundle_t bundle;
    upload_http_request_t request = {0};
    int8_t ret;
    esp_netif_ip_info_t ip_info;

    upload_set_upload_addr();
    if (ethernet_get_ip(&ip_info) != ESP_OK || eth_get_network_cable_status() == 0U ||
        app_get_network_mode() == SERVER_MODE_GPRS) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        return UPLOAD_HTTP_ERR_NET;
    }

    ret = log_prepare_upload_function(&bundle);
    if (ret != LOG_OK) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        return UPLOAD_HTTP_ERR_FILE;
    }
    if (bundle.total_count == 0U) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        (void)log_upload_fail_function();
        return UPLOAD_HTTP_ERR_FILE;
    }

    request.upload_file_name = bundle.log_file_name;
    ret = upload_http_file_function(&request, &s_upload_lwip_transport, NULL);
    upload_set_upload_mode(UPLOAD_MODE_NULL);

    if (ret == UPLOAD_HTTP_OK) {
        (void)log_upload_success_function();
    } else {
        (void)log_upload_fail_function();
    }
    return ret;
}

/*******************************************************************************************************
*    函 数 名: upload_lwip_task
*    功能说明: upload_lwip_task（业务接口实现）
*    形    参: pvParameters
*    返 回 值: static void
*******************************************************************************************************/
static void upload_lwip_task(void *pvParameters)
{
    (void)pvParameters;
    wdt_feed();
    (void)upload_lwip_file_function();
    upload_set_upload_mode(UPLOAD_MODE_NULL);
    s_upload_lwip_exit_req = 1;
    for (;;) {
        vTaskSuspend(NULL);
    }
}

/*******************************************************************************************************
*    函 数 名: upload_lwip_task_create
*    功能说明: upload_lwip_task_create（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void upload_lwip_task_create(void)
{
    if (upload_get_mode_function() != UPLOAD_MODE_LWIP) return;
    if (s_upload_lwip_exit_req || s_upload_lwip_task != NULL) return;

    if (xTaskCreate(upload_lwip_task, "upload_lwip", UPLOAD_LWIP_TASK_STK, NULL,
                    UPLOAD_LWIP_TASK_PRIO, &s_upload_lwip_task) != pdPASS) {
        s_upload_lwip_task = NULL;
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        (void)log_upload_fail_function();
    }
}

/*******************************************************************************************************
*    函 数 名: upload_lwip_delete
*    功能说明: upload_lwip_delete（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void upload_lwip_delete(void)
{
    TaskHandle_t h;
    if (s_upload_lwip_exit_req == 0) return;
    portENTER_CRITICAL(&s_upload_mux);
    h = s_upload_lwip_task;
    s_upload_lwip_task = NULL;
    s_upload_lwip_exit_req = 0;
    portEXIT_CRITICAL(&s_upload_mux);
    if (h != NULL) vTaskDelete(h);
}

/* ======================== 4G 日志上传 ML353 PPP+Socket 传输层(link 3) ======================== */

static int upload_gsm_transport_connect(const char *host, uint16_t port)
{
    if (host == NULL || *host == '\0') return -1;
    (void)ml353_mip_close(ML353_MIP_UPLOAD);
    /* PPP 数据态 UART 被 PPP 帧占用，AT 类兜底激活会被拒绝：直接复用在线 PPP 建链 */
    if (!ml353_ppp_is_data_mode() && ml353_pdp_is_ready() == false && ml353_pdp_activate(15000) != ESP_OK) {
        return -1;
    }
    for (uint8_t retry = 0; retry < 3U; retry++) {
        if (ml353_mip_open(ML353_MIP_UPLOAD, host, port, 15000) == ESP_OK) return 0;
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    return -1;
}

/*******************************************************************************************************
*    函 数 名: upload_gsm_transport_send
*    功能说明: upload_gsm_transport_send（业务接口实现）
*    形    参: data、len
*    返 回 值: static int
*******************************************************************************************************/
static int upload_gsm_transport_send(const uint8_t *data, uint32_t len)
{
    if (data == NULL && len > 0) return -1;
    if (len == 0) return 0;
    /* ml353_mip_send 内部循环 send 直至整包发出（lwIP 按 TCP MSS 分段） */
    return (ml353_mip_send(ML353_MIP_UPLOAD, data, (size_t)len) == ESP_OK) ? 0 : -1;
}

/*******************************************************************************************************
*    函 数 名: upload_gsm_transport_recv
*    功能说明: upload_gsm_transport_recv（业务接口实现）
*    形    参: out_recv_size
*    返 回 值: static int
*******************************************************************************************************/
static int upload_gsm_transport_recv(int *out_recv_size)
{
    uint8_t buf[1024];
    int n;

    if (out_recv_size != NULL) *out_recv_size = 0;
    n = ml353_sock_read(ML353_MIP_UPLOAD, buf, sizeof(buf), 300);
    if (n < 0) return -3;
    if (n == 0) {
        if (ml353_sock_is_disconnected(ML353_MIP_UPLOAD)) return -3;
        return 0;
    }
    if (upload_http_save_response(buf, n) != 0) return -1;
    if (out_recv_size != NULL) *out_recv_size = n;
    return 0;
}

/*******************************************************************************************************
*    函 数 名: upload_gsm_transport_close
*    功能说明: upload_gsm_transport_close（业务接口实现）
*    形    参: 无
*    返 回 值: static void
*******************************************************************************************************/
static void upload_gsm_transport_close(void)
{
    (void)ml353_mip_close(ML353_MIP_UPLOAD);
}

static const upload_http_transport_t s_upload_gsm_transport =
{
    upload_gsm_transport_connect,
    upload_gsm_transport_send,
    upload_gsm_transport_recv,
    upload_gsm_transport_close,
};

/*******************************************************************************************************
*    函 数 名: upload_gsm_file_function
*    功能说明: upload_gsm_file_function（业务接口实现）
*    形    参: 无
*    返 回 值: static int8_t
*******************************************************************************************************/
static int8_t upload_gsm_file_function(void)
{
    log_upload_bundle_t bundle;
    upload_http_request_t request = {0};
    int8_t ret;
    int stat = 0;

    upload_set_upload_addr();
    if (ml353_get_registration(&stat) != ESP_OK || (stat != 1 && stat != 5) ||
        app_get_network_mode() == SERVER_MODE_LWIP) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        return UPLOAD_HTTP_ERR_NET;
    }

    ret = log_prepare_upload_function(&bundle);
    if (ret != LOG_OK) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        return UPLOAD_HTTP_ERR_FILE;
    }
    if (bundle.total_count == 0U) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        (void)log_upload_fail_function();
        return UPLOAD_HTTP_ERR_FILE;
    }

    request.upload_file_name = bundle.log_file_name;
    ret = upload_http_file_function(&request, &s_upload_gsm_transport, NULL);
    upload_set_upload_mode(UPLOAD_MODE_NULL);

    if (ret == UPLOAD_HTTP_OK) {
        (void)log_upload_success_function();
    } else {
        (void)log_upload_fail_function();
    }
    return ret;
}

/*******************************************************************************************************
*    函 数 名: upload_gsm_task
*    功能说明: upload_gsm_task（业务接口实现）
*    形    参: pvParameters
*    返 回 值: static void
*******************************************************************************************************/
static void upload_gsm_task(void *pvParameters)
{
    (void)pvParameters;
    wdt_feed();
    (void)upload_gsm_file_function();
    upload_set_upload_mode(UPLOAD_MODE_NULL);
    s_upload_gsm_exit_req = 1;
    for (;;) {
        vTaskSuspend(NULL);
    }
}

/*******************************************************************************************************
*    函 数 名: upload_gsm_task_create
*    功能说明: upload_gsm_task_create（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void upload_gsm_task_create(void)
{
    if (upload_get_mode_function() != UPLOAD_MODE_GPRS) return;
    if (s_upload_gsm_exit_req || s_upload_gsm_task != NULL) return;

    if (xTaskCreate(upload_gsm_task, "upload_gprs", UPLOAD_GSM_TASK_STK, NULL,
                    UPLOAD_GSM_TASK_PRIO, &s_upload_gsm_task) != pdPASS) {
        s_upload_gsm_task = NULL;
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        (void)log_upload_fail_function();
    }
}

/*******************************************************************************************************
*    函 数 名: upload_gsm_delete
*    功能说明: upload_gsm_delete（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void upload_gsm_delete(void)
{
    TaskHandle_t h;
    if (s_upload_gsm_exit_req == 0) return;
    portENTER_CRITICAL(&s_upload_mux);
    h = s_upload_gsm_task;
    s_upload_gsm_task = NULL;
    s_upload_gsm_exit_req = 0;
    portEXIT_CRITICAL(&s_upload_mux);
    if (h != NULL) vTaskDelete(h);
}

/******************************************  (END OF FILE) **********************************************/
