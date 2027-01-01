/*
*********************************************************************************************************
*    模块名称: tunnel_diag.c
*    功能说明: 摄像机 LAN 直读、绑定 RNDIS 的 ICMP 和独立 TCP 上行测试
*    修改记录 :
*        V1.0    2027-01-01   --       各命令串行执行，不修改 NVS
*        V1.1    2027-01-01   --       改走现有助手端口做回环，按每路 TCP ACK 判断上行完成
*********************************************************************************************************
*/
#include "main.h"
#include "tunnel_diag.h"
#include "ml353_rndis.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "ping/ping_sock.h"
#include "lwip/api.h"
#include "lwip/tcpip.h"
#include "lwip/tcp.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/priv/sockets_priv.h"
#include <errno.h>
#include <fcntl.h>

#define DIAG_BLOCK          4096u
#define DIAG_BYTES          (768u * 1024u)
#define DIAG_MAX_FDS        4
#define DIAG_TIMEOUT        35000u

typedef struct
{
    int fd;
    tunnel_tcp_info_t *info;
} tcp_query_t;

/*****************************************************************************
 * 在 lwIP 线程只读采样，不把内部指针传给其他线程。nrtx 是当前重试计数，
 * 收到新 ACK 会清零，不是整个连接的累计重传数。
 *****************************************************************************/
static void diag_read_pcb(void *arg)
{
    tcp_query_t *q = arg;
    struct lwip_sock *s = lwip_socket_dbg_get_socket(q->fd);
    if (!s || !s->conn || NETCONNTYPE_GROUP(s->conn->type) != NETCONN_TCP) {
        return;
    }
    struct tcp_pcb *p = s->conn->pcb.tcp;
    if (p && p->state == ESTABLISHED) {
        *q->info = (tunnel_tcp_info_t) {
            .valid = 1, .cwnd = p->cwnd, .window = p->snd_wnd,
            .flight = p->snd_nxt - p->lastack, .free_bytes = p->snd_buf,
            .retry = p->nrtx, .rto_ms = (uint32_t)p->rto * TCP_SLOW_INTERVAL,
            .ack_seq = p->lastack,
        };
    }
}

/* 由连接所属任务同步取快照，失败时 valid 保持 0。 */
void tunnel_diag_tcp(int fd, tunnel_tcp_info_t *info)
{
    tcp_query_t query = {fd, info};

    memset(info, 0, sizeof(*info));
    if (fd >= 0) {
        (void)tcpip_callback_wait(diag_read_pcb, &query);
    }
}

/* 单调毫秒计时，短测试按无符号差值计算。 */
static uint32_t diag_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* 吞吐量按十进制 kbit/s 输出。 */
static uint32_t diag_rate(uint32_t bytes, uint32_t ms)
{
    return ms ? (uint32_t)((uint64_t)bytes * 8u / ms) : 0;
}

/* 解析已配置的隧道服务器 IPv4。 */
static int diag_server(const tunnel_param_t *param, struct sockaddr_in *addr)
{
    struct addrinfo hint = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *res = NULL;

    if (!ml353_rndis_is_up() || !param->port || !param->host[0] ||
        getaddrinfo(param->host, NULL, &hint, &res) != 0 || res == NULL) {
        return -1;
    }
    *addr = *(const struct sockaddr_in *)res->ai_addr;
    addr->sin_port = htons(param->port);
    freeaddrinfo(res);
    return 0;
}

/* 在 Ping 任务中只保存 RTT，最后一个回调唤醒命令行。 */
typedef struct
{
    SemaphoreHandle_t done;
    uint32_t samples[5];
    unsigned count;
} diag_ping_t;

/* 取单次应答 RTT，保留零毫秒结果。 */
static void diag_ping_reply(esp_ping_handle_t h, void *arg)
{
    diag_ping_t *p = arg;
    uint32_t ms = 0;
    if (p->count < 5 && esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &ms, sizeof(ms)) == ESP_OK) {
        p->samples[p->count++] = ms;
    }
}

/* ESP-IDF 完成本组有超时限制的探测后通知等待者。 */
static void diag_ping_end(esp_ping_handle_t h, void *arg)
{
    (void)h;
    diag_ping_t *p = arg;
    xSemaphoreGive(p->done);
}

/* 固定走 4G 网卡，避免误测以太网默认路由。 */
static int diag_ping(const struct sockaddr_in *addr)
{
    esp_netif_t *net = ml353_rndis_get_netif();
    int idx = net ? esp_netif_get_netif_impl_index(net) : 0;
    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    esp_ping_handle_t h = NULL;
    diag_ping_t p = {0};
    esp_ping_callbacks_t cb = {.cb_args = &p, .on_ping_success = diag_ping_reply, .on_ping_end = diag_ping_end};
    int rc = 1;

    if (idx <= 0 || !(p.done = xSemaphoreCreateBinary())) {
        return 1;
    }
    cfg.count = 5;
    cfg.interval_ms = 250;
    cfg.timeout_ms = 1000;
    cfg.interface = idx;
    ip_addr_set_ip4_u32(&cfg.target_addr, addr->sin_addr.s_addr);
    if (esp_ping_new_session(&cfg, &cb, &h) == ESP_OK) {
        if (esp_ping_start(h) == ESP_OK) {
            xSemaphoreTake(p.done, portMAX_DELAY);
            printf("PING replies=%u/5 ms=", p.count);
            for (unsigned i = 0; i < p.count; i++) {
                printf("%s%u", i ? "," : "", (unsigned)p.samples[i]);
            }
            printf("\n");
            rc = p.count ? 0 : 1;
        }
        esp_ping_delete_session(h);
    }
    vSemaphoreDelete(p.done);
    return rc;
}

/* 绑定指定接口后限时建链。禁止网卡不可用时回落到另一条路由。 */
static int diag_connect(const struct sockaddr_in *addr, esp_netif_t *net)
{
    struct ifreq req = {0};
    struct timeval tv = {.tv_sec = 4};
    int fd = -1;
    if (!net || !esp_netif_is_netif_up(net) ||
        esp_netif_get_netif_impl_name(net, req.ifr_name) != ESP_OK) {
        return -1;
    }
    fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        return -1;
    }
    if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &req, sizeof(req)) != 0 ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) != 0 ||
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0 ||
        fcntl(fd, F_SETFL, O_NONBLOCK) != 0) {
        goto error;
    }
    if (connect(fd, (const struct sockaddr *)addr, sizeof(*addr)) != 0) {
        fd_set wfds, efds;
        int err = 0;
        socklen_t len = sizeof(err);
        if (errno != EINPROGRESS) {
            goto error;
        }
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        efds = wfds;
        if (select(fd + 1, NULL, &wfds, &efds, &tv) <= 0 ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err) {
            goto error;
        }
    }
    if (fcntl(fd, F_SETFL, 0) == 0) {
        return fd;
    }
error:
    close(fd);
    return -1;
}

/* 短命令或认证帧发送，处理短写。 */
static int diag_write(int fd, const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len) {
        int n = send(fd, p, len, 0);
        if (n <= 0) {
            return -1;
        }
        len -= n;
        p += n;
    }
    return 0;
}

/* 只向已配置摄像机读取静态资源，验证状态与 Content-Length，限时且不保存正文。 */
static int diag_lan(unsigned channel, const char *path, uint8_t *buf)
{
    struct sockaddr_in addr = {.sin_family = AF_INET};
    uint8_t ip[4];
    uint32_t total = 0, first = 0, body = 0, expected = 0;
    int rc = 1;

    if (!channel || channel > CAM_TUNNEL_CAM_MAX || strncmp(path, "/static/", 8) ||
        strstr(path, "..") || strspn(path, "/abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-~") != strlen(path) ||
        app_get_camera_function(ip, channel - 1) != 0) {
        return 1;
    }
    memcpy(&addr.sin_addr.s_addr, ip, 4);
    unsigned port = app_get_camera_port_function(channel - 1);
    addr.sin_port = htons(port ? port : 80);
    uint32_t start = diag_ms();
    int fd = diag_connect(&addr, ethernet_get_netif());
    if (fd < 0) {
        return 1;
    }
    uint32_t conn = diag_ms() - start;
    int len = snprintf((char *)buf, DIAG_BLOCK, "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\nCache-Control: no-cache\r\n\r\n", path);
    if (len <= 0 || len >= DIAG_BLOCK || diag_write(fd, buf, len) != 0) {
        goto done;
    }
    while (diag_ms() - start < 15000u && total < 8u * 1024u * 1024u) {
        uint32_t offset = body ? 0 : total;
        if (offset >= DIAG_BLOCK) {
            break;
        }
        int n = recv(fd, buf + offset, DIAG_BLOCK - offset, 0);
        if (n <= 0) {
            break;
        }
        if (!total) {
            first = diag_ms() - start;
        }
        total += n;
        if (!body) {
            buf[total] = 0;
            char *end = strstr((char *)buf, "\r\n\r\n");
            if (!end) {
                continue;
            }
            *end = 0;
            char *cl = strcasestr((char *)buf, "\r\nContent-Length:");
            if (!cl || strncmp((char *)buf, "HTTP/1.", 7) || strncmp((char *)buf + 8, " 200 ", 5)) {
                break;
            }
            expected = strtoul(cl + 17, NULL, 10);
            body = (uint32_t)(end - (char *)buf) + 4;
        }
        if (expected && total - body == expected) {
            uint32_t ms = diag_ms() - start;
            printf("LAN bytes=%u conn_ms=%u first_ms=%u total_ms=%u kbps=%u\n",
                   (unsigned)expected, (unsigned)conn, (unsigned)first, (unsigned)ms, (unsigned)diag_rate(expected, ms));
            rc = 0;
            break;
        }
    }
done:
    close(fd);
    return rc;
}

/* 临时回环只在串口测速期间启用。经助手端口访问本机通道 0，绝不注册第二个设备。
 * 先回传独立标记并确认，再发送测试字节。仅消费已匹配的流，不解析其他客户端内容。 */
#define DIAG_TAG_LEN    24
#define DIAG_RAW_PORT   9090
static portMUX_TYPE s_diag_mux = portMUX_INITIALIZER_UNLOCKED;
static struct
{
    uint8_t tag[DIAG_MAX_FDS][DIAG_TAG_LEN];
    uint32_t received[DIAG_MAX_FDS];
    uint8_t claimed[DIAG_MAX_FDS];
    unsigned count;
    uint32_t run;
} s_loop;

/* 非测试流返回 0。已识别流仅计数，即使测试超时也不把尾部数据转给本机 Web。 */
uint8_t tunnel_diag_match(const uint8_t *data, uint16_t len, uint32_t *run)
{
    uint8_t lane = 0;
    if (len != DIAG_TAG_LEN || memcmp(data, "P4CHECK:", 8)) {
        return 0;
    }
    portENTER_CRITICAL(&s_diag_mux);
    for (unsigned i = 0; i < s_loop.count; i++) {
        if (!s_loop.claimed[i] && !memcmp(s_loop.tag[i], data, len)) {
            s_loop.claimed[i] = 1;
            *run = s_loop.run;
            lane = i + 1;
            break;
        }
    }
    portEXIT_CRITICAL(&s_diag_mux);
    return lane;
}

/* 在隧道任务中累计回环数据，代次字段使过期数据不影响后续批次。 */
void tunnel_diag_receive(uint8_t lane, uint32_t run, uint16_t len)
{
    portENTER_CRITICAL(&s_diag_mux);
    if (run == s_loop.run && lane && lane <= s_loop.count) {
        s_loop.received[lane - 1] += len;
    }
    portEXIT_CRITICAL(&s_diag_mux);
}

/* 确认每条连接的测试标记已返回，以及每路都收到了预期数据量。 */
static bool diag_received(unsigned lanes, uint32_t expected)
{
    bool ok = true;
    portENTER_CRITICAL(&s_diag_mux);
    for (unsigned i = 0; i < lanes; i++) {
        if (!s_loop.claimed[i] || s_loop.received[i] != expected) {
            ok = false;
        }
    }
    portEXIT_CRITICAL(&s_diag_mux);
    return ok;
}

/* 1/2/4 个独立 TCP 经 RNDIS 连到同一服务器的助手端口。每路以远端 TCP
 * 确认全部测试字节为上行终点，另计共用主隧道的返回时间。总量固定为 768 KiB。 */
static int diag_uplink(struct sockaddr_in addr, unsigned count, uint8_t *buf)
{
    struct device_param *dev = app_get_device_param_function();
    int fd[DIAG_MAX_FDS] = {-1, -1, -1, -1};
    uint32_t sent[DIAG_MAX_FDS] = {0}, base[DIAG_MAX_FDS] = {0}, ack_ms[DIAG_MAX_FDS] = {0};
    uint32_t limit = DIAG_BYTES / count;
    uint32_t start = diag_ms(), ack_all = 0, loop_ms = 0;
    int maxfd = -1, rc = 1;
    const char *phase = "connect";
    unsigned done = 0;
    uint8_t hello[7 + DIAG_TAG_LEN];
    tunnel_tcp_info_t info;

    if (!dev) {
        return 1;
    }
    addr.sin_port = htons(DIAG_RAW_PORT);
    /* 前六位为已配置的本机编号，第七字节 0 是本机通道。 */
    snprintf((char *)hello, 7, "%06lX", (unsigned long)(dev->id.i & 0xFFFFFFu));
    esp_fill_random(buf, DIAG_BLOCK);
    portENTER_CRITICAL(&s_diag_mux);
    s_loop.run++;
    for (unsigned i = 0; i < count; i++) {
        memcpy(s_loop.tag[i], "P4CHECK:", 8);
        memcpy(s_loop.tag[i] + 8, buf + 16 * i, 16);
        s_loop.claimed[i] = 0;
        s_loop.received[i] = 0;
    }
    s_loop.count = count;
    portEXIT_CRITICAL(&s_diag_mux);
    for (unsigned i = 0; i < count; i++) {
        fd[i] = diag_connect(&addr, ml353_rndis_get_netif());
        memcpy(hello + 7, s_loop.tag[i], DIAG_TAG_LEN);
        if (fd[i] < 0 || diag_write(fd[i], hello, sizeof(hello)) != 0) {
            goto cleanup;
        }
        if (fd[i] > maxfd) {
            maxfd = fd[i];
        }
    }
    phase = "loop-tag";
    while (!diag_received(count, 0)) {
        if (diag_ms() - start > 8000u || cam_tunnel_get_state() != CAM_TUNNEL_ST_CONNECTED) {
            goto cleanup;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    /* 以已提交的末字节为基准，避免延迟 ACK 把握手算入测试。 */
    for (unsigned i = 0; i < count; i++) {
        tunnel_diag_tcp(fd[i], &info);
        if (!info.valid) {
            goto cleanup;
        }
        base[i] = info.ack_seq + info.flight;
    }
    esp_fill_random(buf, DIAG_BLOCK);
    ml353_rndis_tx_stat_t before = ml353_rndis_get_tx_stat();
    uint32_t setup = diag_ms() - start;
    start = diag_ms();
    phase = "data";
    while (diag_ms() - start < DIAG_TIMEOUT) {
        struct timeval tv = {.tv_usec = 20000};
        fd_set wfds;
        bool writing = false;
        FD_ZERO(&wfds);
        for (unsigned i = 0; i < count; i++) {
            if (sent[i] < limit) {
                FD_SET(fd[i], &wfds);
                writing = true;
            }
        }
        if (writing) {
            if (select(maxfd + 1, NULL, &wfds, NULL, &tv) < 0) {
                goto cleanup;
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        for (unsigned i = 0; i < count; i++) {
            if (FD_ISSET(fd[i], &wfds)) {
                uint32_t nbytes = limit - sent[i];
                int n = send(fd[i], buf, nbytes < DIAG_BLOCK ? nbytes : DIAG_BLOCK, MSG_DONTWAIT);
                if (n > 0) {
                    sent[i] += n;
                } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != ENOBUFS)) {
                    goto cleanup;
                }
            }
            if (sent[i] == limit && !ack_ms[i]) {
                tunnel_diag_tcp(fd[i], &info);
                if (!info.valid) {
                    goto cleanup;
                }
                if (info.ack_seq == base[i] + limit) {
                    ack_ms[i] = diag_ms() - start;
                    ack_all = ack_ms[i];
                    done++;
                }
            }
        }
        if (!loop_ms && diag_received(count, limit)) {
            loop_ms = diag_ms() - start;
        }
        if (done == count && loop_ms) {
            ml353_rndis_tx_stat_t after = ml353_rndis_get_tx_stat();
            printf("WAN lanes=%u bytes=%u setup_ms=%u total_ms=%u kbps=%u loop_ms=%u usb_bytes=%u usb_ms=%u err=%u ack_ms=",
                   count, DIAG_BYTES, (unsigned)setup, (unsigned)ack_all, (unsigned)diag_rate(DIAG_BYTES, ack_all),
                   (unsigned)loop_ms, (unsigned)(after.bytes - before.bytes),
                   (unsigned)((after.submit_us - before.submit_us) / 1000), (unsigned)(after.errors - before.errors));
            for (unsigned i = 0; i < count; i++) {
                printf("%s%u", i ? "," : "", (unsigned)ack_ms[i]);
            }
            printf("\n");
            rc = 0;
            break;
        }
        if (cam_tunnel_get_state() != CAM_TUNNEL_ST_CONNECTED) {
            goto cleanup;
        }
    }
cleanup:
    portENTER_CRITICAL(&s_diag_mux);
    s_loop.count = 0;
    portEXIT_CRITICAL(&s_diag_mux);
    if (rc) {
        printf("WAN failed phase=%s lanes=%u ack=%u elapsed_ms=%u sent0=%u rx0=%u\n", phase, count,
               done, (unsigned)(diag_ms() - start), (unsigned)sent[0], (unsigned)s_loop.received[0]);
    }
    for (unsigned i = 0; i < count; i++) {
        if (fd[i] >= 0) {
            close(fd[i]);
        }
    }
    return rc;
}

/* 串口按需诊断，禁止在已有业务流时启动高流量测试。 */
int tunnel_diag_command(int argc, char **argv)
{
    struct sockaddr_in addr = {0};
    int rc = 1;
    uint8_t streams = 0;
    tunnel_param_t param = *app_get_tunnel_param_function();

    param.host[sizeof(param.host) - 1] = 0;

    if (argc == 2 && !strcmp(argv[1], "ping")) {
        return diag_server(&param, &addr) ? 1 : diag_ping(&addr);
    }
    cam_tunnel_get_stat(NULL, NULL, &streams);
    if (streams != 0) {
        printf("DIAG busy streams=%u\n", (unsigned)streams);
        return 1;
    }
    uint8_t *buf = malloc(DIAG_BLOCK + 5);
    if (buf == NULL) {
        return 1;
    }
    if (argc == 4 && !strcmp(argv[1], "lan") && strlen(argv[2]) == 1) {
        rc = diag_lan(argv[2][0] - '0', argv[3], buf);
    } else if (argc == 3 && !strcmp(argv[1], "test") && strlen(argv[2]) == 1 &&
               strchr("124", argv[2][0]) && cam_tunnel_get_state() == CAM_TUNNEL_ST_CONNECTED &&
               param.enable && diag_server(&param, &addr) == 0) {
        rc = diag_uplink(addr, argv[2][0] - '0', buf);
    }
    free(buf);
    if (rc) {
        printf("DIAG failed: tun ping | lan <1-6> /static/... | test <1|2|4>\n");
    }
    return rc;
}

/******************************************  (END OF FILE) **********************************************/
