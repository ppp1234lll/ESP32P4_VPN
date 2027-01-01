/*
*********************************************************************************************************
*    函 数 名: 统一 HTTP 客户端封装实现
*    功能说明: http_client.c（基于 ESP-IDF 内置 esp_http_client 组件）
*    形    参: V1.0
*    返 回 值: 有线/4G RNDIS 双通道 HTTP 请求、响应流式回调
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-29   --       新建文件：替换手写 HTTP 组包/响应解析与 BSD socket 传输层
*        V1.1    2027-01-01   --       修复 HEAD 请求在 http_client_request 中误调 esp_http_client_read 返回 ESP_FAIL
*                                     （IDF 先判 ON_DATA 状态再判 HEAD 方法）导致 OTA 拉 crc.bin 大小恒失败：
*                                     对 HTTP_METHOD_HEAD 显式跳过响应体读取循环
*********************************************************************************************************
*/
#include "http_client.h"
#include "ml353.h"
#include "ml353_rndis.h"
#include "esp_log.h"
#include <net/if.h>
#include <string.h>
#include <stdio.h>

static const char *TAG_HTTP = "http_client";

#define HTTP_CLIENT_PATH_MAX      512
#define HTTP_CLIENT_RECV_BUF      1024
#define HTTP_CLIENT_DEFAULT_TMO   10000

/*
*********************************************************************************************************
*    函 数 名: http_client_set_ifname
*    功能说明: 按请求通道绑定输出网卡：4G 通道绑定 RNDIS 网卡，避免 eth 同时在线时选路到有线口
*    形    参: cfg      esp_http_client 配置结构
*              if_req   输出网卡结构（由调用方提供栈空间）
*              via_rndis  是否走 4G RNDIS 通道
*    返 回 值: 0 成功，-1 RNDIS 网卡未就绪
*********************************************************************************************************
*/
static int http_client_set_ifname(esp_http_client_config_t *cfg,
                                       struct ifreq *if_req,
                                       bool via_rndis)
{
    const char *ifname;

    if (!via_rndis)
    {
        return 0;
    }

    ifname = ml353_rndis_get_ifname();
    if (ifname == NULL || ifname[0] == '\0')
    {
        ESP_LOGW(TAG_HTTP, "RNDIS interface not ready");
        return -1;
    }

    memset(if_req, 0, sizeof(*if_req));
    strncpy(if_req->ifr_name, ifname, sizeof(if_req->ifr_name) - 1);
    cfg->if_name = if_req;
    ESP_LOGD(TAG_HTTP, "bind interface %s", ifname);
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: http_client_write_post
*    功能说明: 将 POST 请求体完整写入 HTTP 连接
*    形    参: client     HTTP 客户端句柄
*              post_data  请求体数据
*              post_len   请求体长度
*    返 回 值: 0 成功，-1 失败
*********************************************************************************************************
*/
static int http_client_write_post(esp_http_client_handle_t client,
                                       const uint8_t *post_data,
                                       size_t post_len)
{
    size_t off = 0;

    while (off < post_len)
    {
        int n = esp_http_client_write(client, (const char *)(post_data + off),
                                      (int)(post_len - off));
        if (n <= 0)
        {
            ESP_LOGW(TAG_HTTP, "POST write failed at %u/%u",
                     (unsigned)off, (unsigned)post_len);
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: http_client_request
*    功能说明: 执行一次完整 HTTP 请求（open -> write -> fetch -> read -> close）
*    形    参: req 请求参数
*    返 回 值: 0 传输成功（HTTP 状态码经 out_status 输出），-1 传输失败
*********************************************************************************************************
*/
int http_client_request(const http_client_req_t *req)
{
    esp_http_client_config_t cfg = {0};
    esp_http_client_handle_t client = NULL;
    struct ifreq if_req;
    char path_buf[HTTP_CLIENT_PATH_MAX];
    const char *query = NULL;
    int64_t headers_len;
    int status = 0;
    int write_len = 0;
    char buf[HTTP_CLIENT_RECV_BUF];
    int ret = -1;
    int r;

    if (req == NULL || req->host == NULL || req->path == NULL || req->port == 0)
    {
        return -1;
    }

    /* 拆分 path 与 query，交由 esp_http_client 分别编码 */
    query = strchr(req->path, '?');
    if (query != NULL)
    {
        size_t path_len = (size_t)(query - req->path);
        if (path_len >= sizeof(path_buf))
        {
            return -1;
        }
        memcpy(path_buf, req->path, path_len);
        path_buf[path_len] = '\0';
        cfg.path = path_buf;
        cfg.query = query + 1;
    }
    else
    {
        cfg.path = req->path;
    }

    cfg.host = req->host;
    cfg.port = req->port;
    cfg.method = req->method;
    cfg.timeout_ms = (req->timeout_ms > 0) ? req->timeout_ms : HTTP_CLIENT_DEFAULT_TMO;
    cfg.transport_type = HTTP_TRANSPORT_OVER_TCP;
    cfg.buffer_size = HTTP_CLIENT_RECV_BUF;
    cfg.buffer_size_tx = HTTP_CLIENT_RECV_BUF;

    if (http_client_set_ifname(&cfg, &if_req, req->via_rndis) != 0)
    {
        return -1;
    }

    client = esp_http_client_init(&cfg);
    if (client == NULL)
    {
        ESP_LOGW(TAG_HTTP, "esp_http_client_init failed");
        return -1;
    }

    if (req->range != NULL &&
        esp_http_client_set_header(client, "Range", req->range) != ESP_OK)
    {
        goto cleanup;
    }
    if (req->content_type != NULL &&
        esp_http_client_set_header(client, "Content-Type", req->content_type) != ESP_OK)
    {
        goto cleanup;
    }

    if (req->method == HTTP_METHOD_POST && req->post_data != NULL && req->post_len > 0)
    {
        write_len = (int)req->post_len;
    }

    if (esp_http_client_open(client, write_len) != ESP_OK)
    {
        ESP_LOGW(TAG_HTTP, "open %s:%u failed", req->host, (unsigned)req->port);
        goto cleanup;
    }

    if (write_len > 0 && http_client_write_post(client, req->post_data, req->post_len) != 0)
    {
        esp_http_client_close(client);
        goto cleanup;
    }

    headers_len = esp_http_client_fetch_headers(client);
    if (headers_len < 0)
    {
        ESP_LOGW(TAG_HTTP, "fetch headers failed");
        esp_http_client_close(client);
        goto cleanup;
    }

    status = esp_http_client_get_status_code(client);
    if (req->out_status != NULL)
    {
        *req->out_status = status;
    }
    if (req->out_content_length != NULL)
    {
        *req->out_content_length = (int)esp_http_client_get_content_length(client);
    }

    /* 流式读取响应体（HEAD 响应不进入 ON_DATA 状态，esp_http_client_read 会返回 ESP_FAIL，必须显式跳过） */
    r = 0;
    while (req->method != HTTP_METHOD_HEAD &&
           (r = esp_http_client_read(client, buf, sizeof(buf))) > 0)
    {
        if (req->on_data != NULL && req->on_data(req->ctx, (const uint8_t *)buf, (size_t)r) != 0)
        {
            esp_http_client_close(client);
            goto cleanup;
        }
    }
    if (r < 0)
    {
        ESP_LOGW(TAG_HTTP, "read body failed (status=%d)", status);
        esp_http_client_close(client);
        goto cleanup;
    }

    esp_http_client_close(client);
    ret = 0;

cleanup:
    esp_http_client_cleanup(client);
    return ret;
}
/******************************************  (END OF FILE) **********************************************/
