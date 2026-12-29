/*
*********************************************************************************************************
*    函 数 名: OTA 升级核心与有线/4G HTTP 传输层
*    功能说明: update.c（合并参考工程 update.c / update_lwip.c / update_gsm.c 并适配 ESP32-P4）
*    形    参: V1.3
*    返 回 值: 升级参数管理、Boot 升级状态 NVS 持久化、直写内部 OTA 分区钩子、后台升级任务
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh    参考工程初始版本
*        V1.3    2026-12-26   --       移植 ESP32-P4：合并 update/update_lwip/update_gsm；
*                                      LWIP 改 BSD socket，GPRS 改 ml353 MIP(AT Socket) link 1，
*                                      固件直接经 esp_ota_write 写入内部 OTA 分区并重启切换
*        V1.4   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*        V1.5   2026-12-29   --       4G 通道改走 PPP+socket：ml353 处于 PPP 数据态时 UART 不可发 AT，
*                                     跳过 CGACT 兜底激活直接由 ml353_mip_open 复用在线 PPP 建链
*********************************************************************************************************
*/
#include "main.h"

static portMUX_TYPE s_update_mux = portMUX_INITIALIZER_UNLOCKED;
#include "update.h"
#include "update_http.h"
#include "lwip/ip4_addr.h"
#include "lwip/tcp.h"

#define UPDATE_LWIP_TASK_PRIO       (9U)
#define UPDATE_LWIP_TASK_STK        (8192U)
#define UPDATE_GSM_TASK_PRIO        (9U)
#define UPDATE_GSM_TASK_STK         (8192U)

static update_param_t sg_updateparam_t =
{
    .ip = {DEFALUT_OTA_IP0, DEFALUT_OTA_IP1, DEFALUT_OTA_IP2, DEFALUT_OTA_IP3},
    .port = DEFALUT_OTA_PORT,
};

static TaskHandle_t s_update_lwip_task = NULL;
static volatile uint8_t s_update_lwip_exit_req = 0;
static TaskHandle_t s_update_gsm_task = NULL;
static volatile uint8_t s_update_gsm_exit_req = 0;

/* ---------------- OTA 直写内部 Flash 钩子（供 update_http.c 调用） ---------------- */
static esp_ota_handle_t s_ota_handle = 0;
static const esp_partition_t *s_ota_part = NULL;
static uint32_t s_ota_written = 0;

/*
*********************************************************************************************************
*    函 数 名: ota_port_abort
*    功能说明: 中止未完成的 OTA 写会话并释放句柄状态
*********************************************************************************************************
*/
void ota_port_abort(void)
{
    if (s_ota_handle != 0) {
        (void)esp_ota_abort(s_ota_handle);
        s_ota_handle = 0;
    }
    s_ota_part = NULL;
    s_ota_written = 0;
}

/*
*********************************************************************************************************
*    函 数 名: ota_port_write_chunk
*    功能说明: 按顺序将一块固件数据写入下一个 OTA 分区；首块自动开启 esp_ota_begin
*    形    参: data 数据指针；section_index 当前块序号(0起)；section_len 每块有效字节数
*    返 回 值: 0 成功，其它失败
*********************************************************************************************************
*/
int ota_port_write_chunk(const uint8_t *data, uint32_t section_index, uint32_t section_len)
{
    if (data == NULL || section_len == 0) return -1;

    if (s_ota_part == NULL) {
        if (section_index != 0) return -1; /* 非首块且会话未开启，状态不一致 */
        s_ota_part = esp_ota_get_next_update_partition(NULL);
        if (s_ota_part == NULL) return -1;
        if (esp_ota_begin(s_ota_part, OTA_WITH_SEQUENTIAL_WRITES, &s_ota_handle) != ESP_OK) {
            s_ota_part = NULL;
            s_ota_handle = 0;
            return -1;
        }
        s_ota_written = 0;
    }

    if (section_index * section_len != s_ota_written) {
        ota_port_abort();
        return -1;
    }

    if (esp_ota_write(s_ota_handle, data, section_len) != ESP_OK) {
        ota_port_abort();
        return -1;
    }
    s_ota_written += section_len;
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: ota_port_finish_and_reboot
*    功能说明: 结束 OTA 写会话、校验镜像、设置启动分区并保存成功标记后重启系统
*********************************************************************************************************
*/
void ota_port_finish_and_reboot(uint16_t section_total, uint16_t section_len) __attribute__((noreturn));
/*******************************************************************************************************
*    函 数 名: ota_port_finish_and_reboot
*    功能说明: ota_port_finish_and_reboot（业务接口实现）
*    形    参: section_total、section_len
*    返 回 值: void
*******************************************************************************************************/
void ota_port_finish_and_reboot(uint16_t section_total, uint16_t section_len)
{
    struct BOOT_UPDATE_PARAM p = {0};
    esp_err_t end_ret = ESP_FAIL;

    if (s_ota_handle != 0 && s_ota_part != NULL) {
        end_ret = esp_ota_end(s_ota_handle);
        s_ota_handle = 0;
        if (end_ret == ESP_OK && esp_ota_set_boot_partition(s_ota_part) == ESP_OK) {
            p.is_update = 0;
            p.section_size = section_len;
            p.section_count = section_total;
            p.update_status = UPDATE_SUCCESS;
            save_boot_ota_write_raw(&p);
            vTaskDelay(pdMS_TO_TICKS(300));
            esp_restart();
        }
    }

    /* 校验或设置启动分区失败：记录失败并重启回旧分区，绝不 return（函数声明为 noreturn） */
    ota_port_abort();
    p.is_update = 0;
    p.section_size = 0;
    p.section_count = 0;
    p.update_status = UPDATE_FAILED;
    save_boot_ota_write_raw(&p);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    for (;;) { vTaskDelay(1000); }
}

/* ======================== 更新参数与 Boot 参数存取 ======================== */

void update_status_detection(void)
{
    struct BOOT_UPDATE_PARAM boot_update_param = {0};
    update_read_boot_param(&boot_update_param);

    switch (boot_update_param.update_status)
    {
        case UPDATE_SUCCESS:
            app_report_reply_parameters_function(CONFIGURE_UPDATE_SYSTEM, 0x01);
            http_update_clear_param();
            break;
        case UPDATE_FAILED:
            app_report_reply_parameters_function(CONFIGURE_UPDATE_SYSTEM, 0x00);
            http_update_clear_param();
            break;
        default:
            break;
    }
}

/*******************************************************************************************************
*    函 数 名: update_set_update_addr
*    功能说明: update_set_update_addr（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void update_set_update_addr(void)
{
    struct update_addr *cfg = (struct update_addr *)app_get_http_ota_function();
    if (cfg == NULL) return;
    memcpy(sg_updateparam_t.ip, cfg->ip, 4);
    sg_updateparam_t.port = cfg->port;
}

/*******************************************************************************************************
*    函 数 名: update_set_update_mode
*    功能说明: update_set_update_mode（业务接口实现）
*    形    参: mode
*    返 回 值: void
*******************************************************************************************************/
void update_set_update_mode(uint8_t mode)
{
    sg_updateparam_t.mode = mode;
}

/*******************************************************************************************************
*    函 数 名: update_get_mode_function
*    功能说明: update_get_mode_function（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t update_get_mode_function(void)
{
    return sg_updateparam_t.mode;
}

void *update_get_infor_data_function(void)
{
    return &sg_updateparam_t;
}

/*******************************************************************************************************
*    函 数 名: update_read_boot_param
*    功能说明: update_read_boot_param（业务接口实现）
*    形    参: boot_update_param
*    返 回 值: void
*******************************************************************************************************/
void update_read_boot_param(struct BOOT_UPDATE_PARAM *boot_update_param)
{
    if (boot_update_param == NULL) return;
    save_boot_ota_read_raw(boot_update_param);
}

/*******************************************************************************************************
*    函 数 名: update_write_boot_param
*    功能说明: update_write_boot_param（业务接口实现）
*    形    参: boot_update_param
*    返 回 值: void
*******************************************************************************************************/
void update_write_boot_param(struct BOOT_UPDATE_PARAM *boot_update_param)
{
    if (boot_update_param == NULL) return;
    save_boot_ota_write_raw(boot_update_param);
}


/* ======================== 有线(LWIP) HTTP OTA 传输层(BSD socket) ======================== */

static int s_lwip_ota_sock = -1;

static void http_update_close_connect_by_lwip_internal(void);

/* 通用 TCP 连接（非阻塞 connect + select 超时，避免内核 SYN 超时长时间卡死） */
static int ota_bsd_tcp_connect(const char *host, uint16_t port, uint32_t timeout_ms)
{
    struct addrinfo hints, *res = NULL;
    char port_str[8];
    int fd = -1;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    if (getaddrinfo(host, port_str, &hints, &res) != 0 || res == NULL) return -1;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        freeaddrinfo(res);
        return -1;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    int ret = connect(fd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);
    if (ret < 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }

    if (ret != 0) {
        fd_set wfds;
        struct timeval tv;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        tv.tv_sec = (time_t)(timeout_ms / 1000U);
        tv.tv_usec = (suseconds_t)((timeout_ms % 1000U) * 1000U);
        ret = select(fd + 1, NULL, &wfds, NULL, &tv);
        if (ret <= 0 || !FD_ISSET(fd, &wfds)) {
            close(fd);
            return -1;
        }
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0 || so_err != 0) {
            close(fd);
            return -1;
        }
    }

    (void)fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    struct timeval snd_tv = { .tv_sec = 5, .tv_usec = 0 };
    struct timeval rcv_tv = { .tv_sec = 0, .tv_usec = 200000 };
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rcv_tv, sizeof(rcv_tv));
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    return fd;
}

/*******************************************************************************************************
*    函 数 名: ota_bsd_send_all
*    功能说明: ota_bsd_send_all（业务接口实现）
*    形    参: fd、data、len
*    返 回 值: static int
*******************************************************************************************************/
static int ota_bsd_send_all(int fd, const uint8_t *data, uint32_t len)
{
    uint32_t off = 0;
    while (off < len) {
        int n = send(fd, data + off, (size_t)(len - off), 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        off += (uint32_t)n;
    }
    return 0;
}

/*******************************************************************************************************
*    函 数 名: http_update_connect_server_by_lwip_addr
*    功能说明: http_update_connect_server_by_lwip_addr（业务接口实现）
*    形    参: ip、port
*    返 回 值: static int
*******************************************************************************************************/
static int http_update_connect_server_by_lwip_addr(ip_addr_t *ip, unsigned short port)
{
    update_param_t *updateparam = update_get_infor_data_function();
    char host[24] = {0};
    const char *s = ipaddr_ntoa(ip);

    http_update_close_connect_by_lwip_internal();
    if (s == NULL) return -1;
    snprintf(host, sizeof(host), "%s", s);

    for (uint8_t index = 0; index < 3; index++) {
        int fd = ota_bsd_tcp_connect(host, port, 5000);
        if (fd >= 0) {
            s_lwip_ota_sock = fd;
            updateparam->tcp_t.connect = 1;
            updateparam->tcp_t.state = 2;
            return 0;
        }
        vTaskDelay(pdMS_TO_TICKS(300));
    }
    return -1;
}

/*******************************************************************************************************
*    函 数 名: http_update_close_connect_by_lwip
*    功能说明: http_update_close_connect_by_lwip（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void http_update_close_connect_by_lwip(void)
{
    http_update_close_connect_by_lwip_internal();
}

/*******************************************************************************************************
*    函 数 名: http_update_close_connect_by_lwip_internal
*    功能说明: http_update_close_connect_by_lwip_internal（业务接口实现）
*    形    参: 无
*    返 回 值: static void
*******************************************************************************************************/
static void http_update_close_connect_by_lwip_internal(void)
{
    update_param_t *updateparam = update_get_infor_data_function();
    if (s_lwip_ota_sock >= 0) {
        close(s_lwip_ota_sock);
        s_lwip_ota_sock = -1;
    }
    updateparam->tcp_t.connect = 0;
    updateparam->tcp_t.state = 1;
}

/*******************************************************************************************************
*    函 数 名: http_update_recv_reponse_by_lwip
*    功能说明: http_update_recv_reponse_by_lwip（业务接口实现）
*    形    参: out_recv_size
*    返 回 值: static int
*******************************************************************************************************/
static int http_update_recv_reponse_by_lwip(int *out_recv_size)
{
    uint8_t buf[1024];
    int n;

    if (out_recv_size != NULL) *out_recv_size = 0;
    if (s_lwip_ota_sock < 0) return -1;

    n = (int)recv(s_lwip_ota_sock, buf, sizeof(buf), 0);
    if (n > 0) {
        if (http_update_save_response(buf, n) != 0) return -2;
        if (out_recv_size != NULL) *out_recv_size = n;
        return 0;
    }
    if (n == 0) return -3; /* 对端关闭 */
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT || errno == EINTR) {
        return 0; /* 超时无数据 */
    }
    return -3;
}

/*******************************************************************************************************
*    函 数 名: http_update_send_request_lwip
*    功能说明: http_update_send_request_lwip（业务接口实现）
*    形    参: buf、len
*    返 回 值: static int
*******************************************************************************************************/
static int http_update_send_request_lwip(const char *buf, int len)
{
    if (s_lwip_ota_sock < 0 || buf == NULL || len <= 0) return -1;
    return ota_bsd_send_all(s_lwip_ota_sock, (const uint8_t *)buf, (uint32_t)len);
}

/*******************************************************************************************************
*    函 数 名: http_update_get_info_txt_by_lwip
*    功能说明: http_update_get_info_txt_by_lwip（业务接口实现）
*    形    参: server_ipaddr、server_port
*    返 回 值: int
*******************************************************************************************************/
int http_update_get_info_txt_by_lwip(ip_addr_t *server_ipaddr, uint16_t server_port)
{
    char send_buf[256] = {0};
    int ret = 0;
    const char *host = ipaddr_ntoa(server_ipaddr);

    ret = http_update_connect_server_by_lwip_addr(server_ipaddr, server_port);
    if (ret) return -1;
    led_control_function(LD_LAN, LD_FLICKER);

    int len = http_update_build_info_txt_request(send_buf, sizeof(send_buf), host, server_port);
    ret = (len > 0) ? http_update_send_request_lwip(send_buf, len) : -1;
    if (ret != 0) {
        http_update_close_connect_by_lwip();
        return -2;
    }
    ret = http_update_finish_get_info_txt(http_update_recv_reponse_by_lwip,
                                          http_update_close_connect_by_lwip);
    led_control_function(LD_LAN, LD_OFF);
    return ret;
}

/*******************************************************************************************************
*    函 数 名: resolve_host_to_ipaddr
*    功能说明: resolve_host_to_ipaddr（业务接口实现）
*    形    参: host、out_addr
*    返 回 值: static int
*******************************************************************************************************/
static int resolve_host_to_ipaddr(const char *host, ip_addr_t *out_addr)
{
    struct addrinfo hints, *res = NULL;
    if (host == NULL || out_addr == NULL) return -1;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || res == NULL) return -1;
    struct sockaddr_in *sin = (struct sockaddr_in *)res->ai_addr;
    ip_addr_set_ip4_u32(out_addr, sin->sin_addr.s_addr);
    freeaddrinfo(res);
    return 0;
}

/*******************************************************************************************************
*    函 数 名: http_update_get_crc_bin_file_size_by_lwip
*    功能说明: http_update_get_crc_bin_file_size_by_lwip（业务接口实现）
*    形    参: 无
*    返 回 值: int
*******************************************************************************************************/
int http_update_get_crc_bin_file_size_by_lwip(void)
{
    char send_buf[256] = {0};
    int ret = 0;
    ip_addr_t server_addr;
    memset(&server_addr, 0, sizeof(server_addr));

    if (resolve_host_to_ipaddr(sg_http_update_param.http_host, &server_addr) != 0) return -1;
    memcpy(&sg_http_update_param.http_server_addr, &server_addr, sizeof(ip_addr_t));

    ret = http_update_connect_server_by_lwip_addr(&sg_http_update_param.http_server_addr,
                                                  sg_http_update_param.http_port);
    if (ret) return -3;
    led_control_function(LD_LAN, LD_FLICKER);

    int len = http_update_build_head_request(send_buf, sizeof(send_buf),
                                             sg_http_update_param.http_host,
                                             sg_http_update_param.http_port);
    ret = (len > 0) ? http_update_send_request_lwip(send_buf, len) : -1;
    if (ret != 0) {
        http_update_close_connect_by_lwip();
        return -4;
    }

    ret = http_update_finish_get_crc_bin_size(http_update_recv_reponse_by_lwip,
                                              http_update_close_connect_by_lwip);
    led_control_function(LD_LAN, LD_OFF);
    return ret;
}

/*******************************************************************************************************
*    函 数 名: http_update_get_crc_bin_file_data_by_lwip
*    功能说明: http_update_get_crc_bin_file_data_by_lwip（业务接口实现）
*    形    参: 无
*    返 回 值: int
*******************************************************************************************************/
int http_update_get_crc_bin_file_data_by_lwip(void)
{
    int ret = 0;
    unsigned int crc_check_err_times = 0, connect_times = 0;
    char send_buf[256] = {0};
    const char *host = sg_http_update_param.http_host;
    uint16_t port = sg_http_update_param.http_port;

    sg_http_update_param.section_current = 0;

RECONNECT:
    ret = http_update_connect_server_by_lwip_addr(&sg_http_update_param.http_server_addr, port);
    if (ret) {
        connect_times++;
        if (connect_times > 10) return -1;
        vTaskDelay(pdMS_TO_TICKS(500));
        goto RECONNECT;
    }
    connect_times = 0;
    led_control_function(LD_LAN, LD_FLICKER);

    while (sg_http_update_param.section_current < sg_http_update_param.section_total)
    {
        int len = http_update_build_range_request(send_buf, sizeof(send_buf), host, port);
        ret = (len > 0) ? http_update_send_request_lwip(send_buf, len) : -1;
        if (ret != 0) {
            http_update_close_connect_by_lwip();
            goto RECONNECT;
        }

        ret = http_update_recv_parse_one_chunk(http_update_recv_reponse_by_lwip,
                                               http_update_close_connect_by_lwip);
        if (ret == -1) {
            goto RECONNECT;
        } else if (ret == -2) {
            return -3;
        } else if (ret == 1) {
            crc_check_err_times++;
            if (crc_check_err_times > 10) return -3;
            continue;
        }
        crc_check_err_times = 0;
    }

    http_update_close_connect_by_lwip();
    led_control_function(LD_LAN, LD_OFF);
    return 0;
}

/*******************************************************************************************************
*    函 数 名: update_lwip_task
*    功能说明: update_lwip_task（业务接口实现）
*    形    参: pvParameters
*    返 回 值: static void
*******************************************************************************************************/
static void update_lwip_task(void *pvParameters)
{
    ip_addr_t server_ipaddr;
    uint16_t server_port;
    int ret = 0;
    struct update_addr *param = app_get_http_ota_function();

    (void)pvParameters;
    update_set_update_addr();
    param = app_get_http_ota_function();
    server_port = (uint16_t)param->port;
    server_ipaddr.u_addr.ip4.addr = PP_HTONL(LWIP_MAKEU32(param->ip[0], param->ip[1], param->ip[2], param->ip[3]));
    server_ipaddr.type = IPADDR_TYPE_V4;

    sg_http_update_param.section_len = (UPDATE_CHUNK_SIZE - 2);
    sg_http_update_param.http_response_recv_size = 0;

    ret = http_update_get_info_txt_by_lwip(&server_ipaddr, server_port);
    if ((ret < 0) || (ret == 2)) goto UPDATE_END;

    ret = http_update_get_crc_bin_file_size_by_lwip();
    if (ret < 0) goto UPDATE_END;

    ret = http_update_get_crc_bin_file_data_by_lwip();
    if (ret < 0) goto UPDATE_END;

    http_update_success_reboot();

UPDATE_END:
    http_update_close_connect_by_lwip();
    if (ret < 0) {
        http_update_failed();
        app_report_reply_parameters_function(CONFIGURE_UPDATE_SYSTEM, 0x00);
        vTaskDelay(pdMS_TO_TICKS(1000));
        http_update_clear_param();
    }
    update_set_update_mode(UPDATE_MODE_NULL);
    s_update_lwip_exit_req = 1;
    for (;;) {
        vTaskSuspend(NULL);
    }
}

/*******************************************************************************************************
*    函 数 名: update_lwip_task_create
*    功能说明: update_lwip_task_create（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void update_lwip_task_create(void)
{
    if (update_get_mode_function() != UPDATE_MODE_LWIP) return;
    if (s_update_lwip_exit_req) return;
    if (s_update_lwip_task != NULL) return;

    if (xTaskCreate(update_lwip_task, "ota_lwip", UPDATE_LWIP_TASK_STK, NULL,
                    UPDATE_LWIP_TASK_PRIO, &s_update_lwip_task) != pdPASS) {
        s_update_lwip_task = NULL;
        http_update_failed();
        update_set_update_mode(UPDATE_MODE_NULL);
    }
}

/*******************************************************************************************************
*    函 数 名: update_lwip_delete
*    功能说明: update_lwip_delete（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void update_lwip_delete(void)
{
    TaskHandle_t h;
    if (s_update_lwip_exit_req == 0) return;
    portENTER_CRITICAL(&s_update_mux);
    h = s_update_lwip_task;
    s_update_lwip_task = NULL;
    s_update_lwip_exit_req = 0;
    portEXIT_CRITICAL(&s_update_mux);
    if (h != NULL) vTaskDelete(h);
}

/*******************************************************************************************************
*    函 数 名: update_lwip_is_running
*    功能说明: update_lwip_is_running（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t update_lwip_is_running(void)
{
    return (s_update_lwip_task != NULL && !s_update_lwip_exit_req) ? 1U : 0U;
}

/* ======================== 无线(GPRS / ML353 PPP+Socket) HTTP OTA 传输层 ======================== */

static int http_update_connect_server_by_gprs(const char *host, unsigned short port, unsigned int retry_delay_ms)
{
    update_param_t *updateparam = update_get_infor_data_function();

    (void)ml353_mip_close(ML353_MIP_OTA);
    updateparam->gprs_t.connect = 0;

    /* PPP 数据态 UART 被 PPP 帧占用，AT 类兜底激活会被拒绝：直接复用在线 PPP 建链 */
    if (!ml353_ppp_is_data_mode() && ml353_pdp_is_ready() == false && ml353_pdp_activate(15000) != ESP_OK) {
        return -1;
    }

    for (unsigned char index = 0; index < 3; index++) {
        if (ml353_mip_open(ML353_MIP_OTA, host, port, 15000) == ESP_OK) {
            updateparam->gprs_t.connect = 1;
            return 0;
        }
        vTaskDelay(pdMS_TO_TICKS(retry_delay_ms > 0 ? retry_delay_ms : 50));
    }
    updateparam->gprs_t.connect = 0;
    return -1;
}

/*******************************************************************************************************
*    函 数 名: http_update_close_connect_by_gprs
*    功能说明: http_update_close_connect_by_gprs（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void http_update_close_connect_by_gprs(void)
{
    update_param_t *updateparam = update_get_infor_data_function();
    (void)ml353_mip_close(ML353_MIP_OTA);
    updateparam->gprs_t.connect = 0;
}

/*******************************************************************************************************
*    函 数 名: http_update_recv_reponse_by_gprs
*    功能说明: http_update_recv_reponse_by_gprs（业务接口实现）
*    形    参: out_recv_size
*    返 回 值: static int
*******************************************************************************************************/
static int http_update_recv_reponse_by_gprs(int *out_recv_size)
{
    uint8_t buf[1024];
    int n;

    if (out_recv_size != NULL) *out_recv_size = 0;
    n = ml353_sock_read(ML353_MIP_OTA, buf, sizeof(buf), 200);
    if (n < 0) return -3;
    if (n == 0) {
        if (ml353_sock_is_disconnected(ML353_MIP_OTA)) return -3;
        return 0;
    }
    if (http_update_save_response(buf, n) != 0) return -2;
    if (out_recv_size != NULL) *out_recv_size = n;
    return 0;
}

/*******************************************************************************************************
*    函 数 名: http_update_send_request_gprs
*    功能说明: http_update_send_request_gprs（业务接口实现）
*    形    参: buf、len
*    返 回 值: static int
*******************************************************************************************************/
static int http_update_send_request_gprs(const char *buf, int len)
{
    if (buf == NULL || len <= 0) return -1;
    return (ml353_mip_send(ML353_MIP_OTA, (const uint8_t *)buf, (size_t)len) == ESP_OK) ? 0 : -1;
}

/*******************************************************************************************************
*    函 数 名: http_update_get_info_txt_by_gprs
*    功能说明: http_update_get_info_txt_by_gprs（业务接口实现）
*    形    参: server_ipaddr、server_port
*    返 回 值: int
*******************************************************************************************************/
int http_update_get_info_txt_by_gprs(ip_addr_t *server_ipaddr, uint16_t server_port)
{
    char send_buf[256] = {0};
    int ret = 0;
    const char *host = ipaddr_ntoa(server_ipaddr);

    if (host == NULL) return -1;
    ret = http_update_connect_server_by_gprs(host, server_port, 1000);
    if (ret) return -1;
    led_control_function(LD_GPRS, LD_FLICKER);

    int len = http_update_build_info_txt_request(send_buf, sizeof(send_buf), host, server_port);
    ret = (len > 0) ? http_update_send_request_gprs(send_buf, len) : -1;
    if (ret != 0) {
        http_update_close_connect_by_gprs();
        return -2;
    }
    ret = http_update_finish_get_info_txt(http_update_recv_reponse_by_gprs,
                                          http_update_close_connect_by_gprs);
    led_control_function(LD_GPRS, LD_OFF);
    return ret;
}

/*******************************************************************************************************
*    函 数 名: http_update_get_crc_bin_file_size_by_gprs
*    功能说明: http_update_get_crc_bin_file_size_by_gprs（业务接口实现）
*    形    参: 无
*    返 回 值: int
*******************************************************************************************************/
int http_update_get_crc_bin_file_size_by_gprs(void)
{
    char send_buf[256] = {0};
    int ret = 0;

    ret = http_update_connect_server_by_gprs(sg_http_update_param.http_host,
                                             sg_http_update_param.http_port, 200);
    if (ret) return -1;
    led_control_function(LD_GPRS, LD_FLICKER);

    int len = http_update_build_head_request(send_buf, sizeof(send_buf),
                                             sg_http_update_param.http_host,
                                             sg_http_update_param.http_port);
    ret = (len > 0) ? http_update_send_request_gprs(send_buf, len) : -1;
    if (ret != 0) {
        http_update_close_connect_by_gprs();
        return -4;
    }
    ret = http_update_finish_get_crc_bin_size(http_update_recv_reponse_by_gprs,
                                              http_update_close_connect_by_gprs);
    led_control_function(LD_GPRS, LD_OFF);
    return ret;
}

/*******************************************************************************************************
*    函 数 名: gsm_ota_wait_cereg
*    功能说明: gsm_ota_wait_cereg（业务接口实现）
*    形    参: max_wait_ms
*    返 回 值: static int
*******************************************************************************************************/
static int gsm_ota_wait_cereg(uint32_t max_wait_ms)
{
    uint32_t waited = 0;
    int stat = 0;
    while (waited <= max_wait_ms) {
        if (ml353_get_registration(&stat) == ESP_OK && (stat == 1 || stat == 5)) return 0;
        vTaskDelay(pdMS_TO_TICKS(1000));
        waited += 1000;
    }
    return -1;
}

/*******************************************************************************************************
*    函 数 名: http_update_get_crc_bin_file_data_by_gprs
*    功能说明: http_update_get_crc_bin_file_data_by_gprs（业务接口实现）
*    形    参: 无
*    返 回 值: int
*******************************************************************************************************/
int http_update_get_crc_bin_file_data_by_gprs(void)
{
    int ret = 0;
    unsigned int crc_check_err_times = 0, connect_times = 0;
    char send_buf[256] = {0};
    const char *host = sg_http_update_param.http_host;
    uint16_t port = sg_http_update_param.http_port;

    sg_http_update_param.section_current = 0;

RECONNECT:
    ret = http_update_connect_server_by_gprs(host, port, 200);
    if (ret) {
        connect_times++;
        if (connect_times > 10) return -1;
        if (gsm_ota_wait_cereg(20000) != 0) return -1;
        goto RECONNECT;
    }
    connect_times = 0;
    led_control_function(LD_GPRS, LD_FLICKER);

    while (sg_http_update_param.section_current < sg_http_update_param.section_total)
    {
        int len = http_update_build_range_request(send_buf, sizeof(send_buf), host, port);
        ret = (len > 0) ? http_update_send_request_gprs(send_buf, len) : -1;
        if (ret != 0) {
            http_update_close_connect_by_gprs();
            goto RECONNECT;
        }

        ret = http_update_recv_parse_one_chunk(http_update_recv_reponse_by_gprs,
                                               http_update_close_connect_by_gprs);
        if (ret == -1) {
            goto RECONNECT;
        } else if (ret == -2) {
            return -2;
        } else if (ret == 1) {
            crc_check_err_times++;
            if (crc_check_err_times > 10) return -3;
            continue;
        }
        crc_check_err_times = 0;
    }

    http_update_close_connect_by_gprs();
    led_control_function(LD_GPRS, LD_OFF);
    return 0;
}

/*******************************************************************************************************
*    函 数 名: update_gsm_task
*    功能说明: update_gsm_task（业务接口实现）
*    形    参: pvParameters
*    返 回 值: static void
*******************************************************************************************************/
static void update_gsm_task(void *pvParameters)
{
    struct update_addr *param;
    int ret = 0;
    ip_addr_t server_ipaddr;
    uint16_t server_port;

    (void)pvParameters;
    update_set_update_addr();

    if (ml353_get_registration(&ret) != ESP_OK || (ret != 1 && ret != 5)) {
        ret = -1;
        goto UPDATE_END;
    }
    (void)ml353_mip_close(ML353_MIP_OTA);
    led_control_function(LD_GPRS, LD_OFF);

    param = app_get_http_ota_function();
    server_port = (uint16_t)param->port;
    server_ipaddr.u_addr.ip4.addr = PP_HTONL(LWIP_MAKEU32(param->ip[0], param->ip[1], param->ip[2], param->ip[3]));
    server_ipaddr.type = IPADDR_TYPE_V4;

    sg_http_update_param.section_len = (UPDATE_CHUNK_SIZE - 2);
    sg_http_update_param.http_response_recv_size = 0;

    ret = http_update_get_info_txt_by_gprs(&server_ipaddr, server_port);
    if ((ret < 0) || (ret == 2)) goto UPDATE_END;

    ret = http_update_get_crc_bin_file_size_by_gprs();
    if (ret < 0) goto UPDATE_END;

    ret = http_update_get_crc_bin_file_data_by_gprs();
    if (ret < 0) goto UPDATE_END;

    http_update_success_reboot();

UPDATE_END:
    http_update_close_connect_by_gprs();
    if (ret < 0) {
        http_update_failed();
        app_report_reply_parameters_function(CONFIGURE_UPDATE_SYSTEM, 0x00);
        vTaskDelay(pdMS_TO_TICKS(1000));
        http_update_clear_param();
    }
    update_set_update_mode(UPDATE_MODE_NULL);
    s_update_gsm_exit_req = 1;
    for (;;) {
        vTaskSuspend(NULL);
    }
}

/*******************************************************************************************************
*    函 数 名: update_gsm_task_create
*    功能说明: update_gsm_task_create（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void update_gsm_task_create(void)
{
    if (update_get_mode_function() != UPDATE_MODE_GPRS) return;
    if (s_update_gsm_exit_req) return;
    if (s_update_gsm_task != NULL) return;

    if (xTaskCreate(update_gsm_task, "ota_gprs", UPDATE_GSM_TASK_STK, NULL,
                    UPDATE_GSM_TASK_PRIO, &s_update_gsm_task) != pdPASS) {
        s_update_gsm_task = NULL;
        http_update_failed();
        update_set_update_mode(UPDATE_MODE_NULL);
    }
}

/*******************************************************************************************************
*    函 数 名: update_gsm_delete
*    功能说明: update_gsm_delete（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void update_gsm_delete(void)
{
    TaskHandle_t h;
    if (s_update_gsm_exit_req == 0) return;
    portENTER_CRITICAL(&s_update_mux);
    h = s_update_gsm_task;
    s_update_gsm_task = NULL;
    s_update_gsm_exit_req = 0;
    portEXIT_CRITICAL(&s_update_mux);
    if (h != NULL) vTaskDelete(h);
}

/*******************************************************************************************************
*    函 数 名: update_gsm_is_running
*    功能说明: update_gsm_is_running（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t update_gsm_is_running(void)
{
    return (s_update_gsm_task != NULL && !s_update_gsm_exit_req) ? 1U : 0U;
}

/******************************************  (END OF FILE) **********************************************/
