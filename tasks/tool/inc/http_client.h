/*
*********************************************************************************************************
*    函 数 名: 统一 HTTP 客户端封装接口声明
*    功能说明: http_client.h（基于 ESP-IDF 内置 esp_http_client 组件的共享 HTTP 请求接口）
*    形    参: V1.0
*    返 回 值: 供 OTA 升级与日志上传共用的 HTTP 请求接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-29   --       新建文件：替换 update_http / upload_http 手写 HTTP 协议与 BSD socket
*********************************************************************************************************
*/
#ifndef __HTTP_CLIENT_H
#define __HTTP_CLIENT_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "esp_http_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 响应体流式回调：返回非 0 表示上层中止接收 */
typedef int (*http_client_on_data_t)(void *ctx, const uint8_t *data, size_t len);

/* 单次 HTTP 请求参数 */
typedef struct
{
    const char *host;                    /* 服务器 IP 或域名（必填） */
    uint16_t port;                       /* 服务器端口（必填） */
    const char *path;                    /* 请求路径，可带 query（必填） */
    esp_http_client_method_t method;     /* HTTP_METHOD_GET / HEAD / POST */
    const char *range;                   /* Range 头内容，NULL 表示不设置 */
    const char *content_type;            /* Content-Type 头内容，NULL 表示不设置 */
    const uint8_t *post_data;            /* POST 请求体，NULL 表示无请求体 */
    size_t post_len;                     /* POST 请求体长度 */
    bool via_rndis;                        /* true=绑定 4G RNDIS 网卡，false=默认网卡(有线) */
    int timeout_ms;                      /* 网络超时(ms)，<=0 时使用默认 10000ms */
    http_client_on_data_t on_data;       /* 响应体流式回调，可为 NULL（丢弃响应体） */
    void *ctx;                           /* 回调上下文 */
    int *out_status;                     /* 输出 HTTP 状态码，可为 NULL */
    int *out_content_length;             /* 输出响应 Content-Length，可为 NULL */
} http_client_req_t;

/* 执行一次完整的 HTTP 请求；0 成功（HTTP 状态码由 out_status 返回），-1 传输层失败 */
int http_client_request(const http_client_req_t *req);

#ifdef __cplusplus
}
#endif

#endif /* __HTTP_CLIENT_H */
/******************************************  (END OF FILE) **********************************************/
