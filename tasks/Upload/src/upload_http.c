/*
*********************************************************************************************************
*    函 数 名: HTTP 分片上传内核
*    功能说明: upload_http.c（基于 ESP-IDF 内置 esp_http_client + mbedtls MD5）
*    形    参: V2.0
*    返 回 值: 三步分片上传(start -> chunk -> finish)，传输层由 esp_http_client 承载
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-23   zb/zh    建立文件头
*        V1.1    2026-11-23   zb/zh    上传各阶段(连接/start/chunk/finish)增加 [UPLOAD] 进度打印
*        V1.2    2026-11-23   zb/zh    start 应答解析失败时打印服务端原始应答内容，定位 -27 错误原因
*        V1.3    2026-11-23   zb/zh    start 解析打印改为跳过 HTTP 头输出 body，并打印 api_ok/code/id_ret 中间值
*        V1.4    2026-11-23   zb/zh    上传 deviceSn 按 configUSE_DEVICE_TYPE 区分：=1 用 6 位十六进制(如 0B2CC3)，=0 用十进制
*        V1.5    2026-11-23   zb/zh    上传 deviceSn 的 6 位十六进制改为小写(%06lx)，与上报帧 TID 格式一致(如 0b2cc3)
*        V1.6    2026-12-07   zb/zh    上传 deviceSn 改回 6 位大写十六进制(%06lX)，与平台设备编号 0B2CC3 一致
*        V1.7    2026-12-26   --       移植 HTTP 文件上传实现并适配 lwIP v6 与 ML353 MIP 通道
*        V1.8    2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h
*        V2.0    2026-12-29   --       移除手写 HTTP 组包/响应解析与自定义 socket 回调，改用
*                                      esp_http_client；手写 MD5 改用 mbedtls/md.h
*        V2.1    2026-12-31   --       新增 upload_http_file_function_ex() 与 upload_http_source_t 通用数据源
*                                      回调（用于 USB 摄像头抓拍照片按 PHOTO 类型上传）；上传入口加互斥锁保护
*                                      静态会话上下文 s_ctx/s_body/s_chunk，避免与日志上传并发冲突
*        V2.2    2026-12-31   --       修复 start 应答 uploadId 解析：平台实际返回 {"code":200,"data":{"uploadId":"..."}}
*                                      （uploadId 嵌套在 data 内，原只查顶层导致 -27）；兼容顶层 uploadId、data.uploadId
*                                      与 data 为字符串三种形式；start 失败补充打印服务端应答体
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "upload_http.h"
#include "upload.h"
#include "main.h"
#include "http_client.h"
#include "cJSON.h"
#include "mbedtls/md.h"

static const char *TAG = "upload_http";

/* multipart/form-data 分片上传边界 */
#define UPLOAD_HTTP_BOUNDARY              "----FNLOG_UPLOAD_BOUNDARY"
#define UPLOAD_HTTP_FORM_MAX              512    /* multipart 表单头缓冲 */
#define UPLOAD_HTTP_TAIL_MAX              64     /* multipart 结束边界缓冲 */
#define UPLOAD_HTTP_BODY_MAX              (UPLOAD_HTTP_FORM_MAX + UPLOAD_HTTP_CHUNK_SIZE + UPLOAD_HTTP_TAIL_MAX)
#define UPLOAD_HTTP_RESP_MAX              1024   /* 响应体缓冲 */
#define UPLOAD_HTTP_RECV_TIMEOUT_MS       10000U /* 网络超时(ms) */
#define UPLOAD_HTTP_CHUNK_RETRY_MAX       3      /* 分片上传失败重试次数 */
#define UPLOAD_HTTP_API_CODE_OK           200    /* 接口 JSON 成功 code 值 */
#define UPLOAD_HTTP_MD5_HEX_MAX           33U    /* MD5 十六进制字符串长度(32+1) */

/*
 * 上传会话上下文: 集中保存一次上传的所有共享状态
 */
typedef struct
{
    char        host[16];              /* 服务器 IP(来自 sg_uploadparam_t) */
    uint16_t    port;
    bool        via_rndis;               /* 是否走 4G PPP 网卡 */
    const char *file_name;             /* 上传日志文件名(来自 log.c) */
    uint8_t     md5_enable;            /* finish 是否携带 md5 */
    uint32_t    total_chunks;          /* 总分片数 */
    char        upload_id[UPLOAD_HTTP_UPLOAD_ID_MAX];
    char        md5_hex[UPLOAD_HTTP_MD5_HEX_MAX];
    char        resp[UPLOAD_HTTP_RESP_MAX]; /* HTTP 响应体缓冲 */
    int         resp_len;                   /* 已接收字节数 */
    int         status;                     /* 最近一次 HTTP 状态码 */
} upload_http_ctx_t;

static upload_http_ctx_t s_ctx;
static uint8_t s_body[UPLOAD_HTTP_BODY_MAX];     /* chunk multipart body 组包缓冲 */
static uint8_t s_chunk[UPLOAD_HTTP_CHUNK_SIZE];  /* 分片文件读缓冲 */
static SemaphoreHandle_t s_upload_api_mutex = NULL; /* 上传会话互斥锁（保护 s_ctx/s_body/s_chunk） */
static portMUX_TYPE s_upload_api_mux = portMUX_INITIALIZER_UNLOCKED;

static int upload_http_api_ok(void);             /* 前置声明：upload_http_post_chunk 在前部调用 */

/*
*********************************************************************************************************
*    函 数 名: upload_http_session_lock
*    功能说明: 获取上传会话互斥锁（懒初始化信号量，保护静态会话缓冲不被并发上传任务覆盖）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void upload_http_session_lock(void)
{
    SemaphoreHandle_t m;

    if (s_upload_api_mutex == NULL)
    {
        m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_upload_api_mux);
        if (s_upload_api_mutex == NULL)
        {
            s_upload_api_mutex = m;
            m = NULL;
        }
        portEXIT_CRITICAL(&s_upload_api_mux);
        if (m != NULL)
        {
            vSemaphoreDelete(m);
        }
    }
    if (s_upload_api_mutex != NULL)
    {
        (void)xSemaphoreTake(s_upload_api_mutex, portMAX_DELAY);
    }
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_session_unlock
*    功能说明: 释放上传会话互斥锁
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void upload_http_session_unlock(void)
{
    if (s_upload_api_mutex != NULL)
    {
        (void)xSemaphoreGive(s_upload_api_mutex);
    }
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_safe_str
*    功能说明: 取有效字符串,空指针或空串时返回默认值。
*********************************************************************************************************
*/
static const char *upload_http_safe_str(const char *str, const char *def)
{
    return ((str != NULL) && (str[0] != '\0')) ? str : def;
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_get_device_id
*    功能说明: 从系统参数(sg_sysparam_t.device)获取设备编号并格式化为十六进制字符串。
*********************************************************************************************************
*/
static void upload_http_get_device_id(char *out, uint32_t size)
{
    struct device_param *dev = (struct device_param *)app_get_device_param_function();
    uint32_t id = (dev != NULL) ? (dev->id.i & 0x00FFFFFFUL) : 0U;

    if ((id == 0U) || (id == 0x00FFFFFFUL))
    {
        id = 3U;
    }
#if (configUSE_DEVICE_TYPE == 1)
    snprintf(out, size, "%06lX", (unsigned long)id);   /* 6 位大写十六进制，与上报帧 TID=%06X 一致(如 0B2CC3) */
#else
    snprintf(out, size, "%lu", (unsigned long)id);     /* 十进制 */
#endif
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_md5_to_hex
*    功能说明: 将 16 字节 MD5 摘要转为 32 位小写十六进制字符串。
*********************************************************************************************************
*/
static void upload_http_md5_to_hex(const unsigned char *digest, char *out)
{
    static const char tab[] = "0123456789abcdef";
    uint32_t i;

    for (i = 0U; i < 16U; i++)
    {
        out[i * 2U]      = tab[(digest[i] >> 4) & 0x0FU];
        out[i * 2U + 1U] = tab[digest[i] & 0x0FU];
    }
    out[32] = '\0';
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_on_data
*    功能说明: 响应体流式回调，追加到 s_ctx.resp（esp_http_client 已剥离 HTTP 头）
*********************************************************************************************************
*/
static int upload_http_on_data(void *ctx, const uint8_t *data, size_t len)
{
    int avail;

    (void)ctx;
    avail = (int)sizeof(s_ctx.resp) - 1 - s_ctx.resp_len;
    if (avail <= 0)
    {
        return 0;
    }
    if ((int)len > avail)
    {
        len = (size_t)avail;
    }
    memcpy(s_ctx.resp + s_ctx.resp_len, data, len);
    s_ctx.resp_len += (int)len;
    s_ctx.resp[s_ctx.resp_len] = '\0';
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_post
*    功能说明: 通过 esp_http_client 发送 POST 请求并收集响应体
*    形    参: path         请求路径(含 query)
*              content_type Content-Type 头内容，NULL 表示不设置
*              post_data    请求体，NULL 表示无请求体
*              post_len     请求体长度
*    返 回 值: 0 成功(HTTP 2xx)，-1 失败
*********************************************************************************************************
*/
static int upload_http_post(const char *path, const char *content_type,
                            const uint8_t *post_data, size_t post_len)
{
    http_client_req_t req = {0};
    int status = 0;

    s_ctx.resp_len = 0;
    s_ctx.resp[0] = '\0';
    s_ctx.status = 0;

    req.host = s_ctx.host;
    req.port = s_ctx.port;
    req.path = path;
    req.method = HTTP_METHOD_POST;
    req.content_type = content_type;
    req.post_data = post_data;
    req.post_len = post_len;
    req.via_rndis = s_ctx.via_rndis;
    req.timeout_ms = UPLOAD_HTTP_RECV_TIMEOUT_MS;
    req.on_data = upload_http_on_data;
    req.out_status = &status;

    if (http_client_request(&req) != 0)
    {
        return -1;
    }
    s_ctx.status = status;
    return ((status >= 200) && (status < 300)) ? 0 : -1;
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_post_query
*    功能说明: 发送无请求体的 POST(start/finish)，收应答。
*    返 回 值: 0 成功(HTTP 2xx)，-1 失败。
*********************************************************************************************************
*/
static int upload_http_post_query(const char *path)
{
    return upload_http_post(path, NULL, NULL, 0U);
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_post_chunk
*    功能说明: 组 multipart 分片请求并通过 esp_http_client 发送，收应答并校验 code==200。
*    返 回 值: 0 成功，-1 失败。
*********************************************************************************************************
*/
static int upload_http_post_chunk(uint32_t index, const uint8_t *data, uint16_t len)
{
    char content_type[128];
    uint32_t pos;
    int n;

    /* multipart body */
    n = snprintf((char *)s_body, UPLOAD_HTTP_BODY_MAX,
                 "--%s\r\nContent-Disposition: form-data; name=\"uploadId\"\r\n\r\n%s\r\n"
                 "--%s\r\nContent-Disposition: form-data; name=\"chunkIndex\"\r\n\r\n%lu\r\n"
                 "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\n"
                 "Content-Type: application/octet-stream\r\n\r\n",
                 UPLOAD_HTTP_BOUNDARY, s_ctx.upload_id,
                 UPLOAD_HTTP_BOUNDARY, (unsigned long)index,
                 UPLOAD_HTTP_BOUNDARY, s_ctx.file_name);
    if ((n < 0) || (((uint32_t)n + len + UPLOAD_HTTP_TAIL_MAX) >= UPLOAD_HTTP_BODY_MAX))
    {
        return -1;
    }
    pos = (uint32_t)n;
    memcpy(s_body + pos, data, len);
    pos += len;

    n = snprintf((char *)s_body + pos, UPLOAD_HTTP_BODY_MAX - pos, "\r\n--%s--\r\n",
                 UPLOAD_HTTP_BOUNDARY);
    if (n < 0)
    {
        return -1;
    }
    pos += (uint32_t)n;

    snprintf(content_type, sizeof(content_type),
             "multipart/form-data; boundary=%s", UPLOAD_HTTP_BOUNDARY);

    if (upload_http_post(UPLOAD_HTTP_PATH_CHUNK, content_type, s_body, pos) != 0)
    {
        return -1;
    }
    return upload_http_api_ok();
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_json_int
*    功能说明: 从响应体中按 "key" 提取整型字段。
*    形    参: key 字段名；out 输出整型指针
*    返 回 值: 0 成功，-1 失败。
*********************************************************************************************************
*/
static int upload_http_json_int(const char *key, int *out)
{
    cJSON *root = cJSON_ParseWithLength(s_ctx.resp, (size_t)s_ctx.resp_len);
    cJSON *item = root ? cJSON_GetObjectItemCaseSensitive(root, key) : NULL;
    int ret = -1;

    if (cJSON_IsNumber(item))
    {
        *out = item->valueint;
        ret = 0;
    }
    cJSON_Delete(root);
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_json_upload_id
*    功能说明: 从 start 应答 JSON 中提取 uploadId：兼容顶层 "uploadId"、"data":{"uploadId":...} 及 "data":"..." 三种格式
*    形    参: out : 输出缓冲；size : 缓冲容量
*    返 回 值: 0 成功，-1 未找到有效 uploadId
*********************************************************************************************************
*/
static int upload_http_json_upload_id(char *out, uint32_t size)
{
    cJSON *root = cJSON_ParseWithLength(s_ctx.resp, (size_t)s_ctx.resp_len);
    cJSON *item = root ? cJSON_GetObjectItemCaseSensitive(root, "uploadId") : NULL;
    cJSON *data = root ? cJSON_GetObjectItemCaseSensitive(root, "data") : NULL;
    int ret = -1;

    if (cJSON_IsObject(data))
    {
        item = cJSON_GetObjectItemCaseSensitive(data, "uploadId");
    }
    else if (cJSON_IsString(data))
    {
        item = data;
    }

    if (cJSON_IsString(item) && (item->valuestring != NULL) &&
        (item->valuestring[0] != '\0') && (strlen(item->valuestring) < size))
    {
        strcpy(out, item->valuestring);
        ret = 0;
    }
    cJSON_Delete(root);
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_api_ok
*    功能说明: 校验应答 JSON 的 code 字段是否为 200。
*    返 回 值: 0 是，-1 否。
*********************************************************************************************************
*/
static int upload_http_api_ok(void)
{
    int code = 0;
    return ((upload_http_json_int("code", &code) == 0) && (code == UPLOAD_HTTP_API_CODE_OK)) ? 0 : -1;
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_do_start
*    功能说明: 第 1 步——POST start 上报设备/文件信息,解析获取 uploadId。
*    返 回 值: UPLOAD_HTTP_OK 或错误码。
*********************************************************************************************************
*/
static int8_t upload_http_do_start(const upload_http_request_t *request, uint32_t file_size)
{
    char device_id[16] = {0};
    char query[UPLOAD_HTTP_QUERY_PATH_MAX];
    int n;

    upload_http_get_device_id(device_id, sizeof(device_id));

    n = snprintf(query, sizeof(query),
                 "%s?deviceSn=%s&totalSize=%lu&totalChunks=%lu&fileName=%s&logType=%s",
                 UPLOAD_HTTP_PATH_START, device_id,
                 (unsigned long)file_size, (unsigned long)s_ctx.total_chunks,
                 s_ctx.file_name, upload_http_safe_str(request->log_type, "SYSTEM"));
    if ((n < 0) || (n >= (int)sizeof(query)))
    {
        return UPLOAD_HTTP_ERR_PARAM;
    }

    ESP_LOGD(TAG,"[UPLOAD] start URL=http://%s:%u%s\n",
                 s_ctx.host, (unsigned int)s_ctx.port, query);
    if (upload_http_post_query(query) != 0)
    {
        return (s_ctx.status == 0) ? UPLOAD_HTTP_ERR_RESPONSE : UPLOAD_HTTP_ERR_STATUS;
    }
    {
        int api_ok = upload_http_api_ok();
        int id_ret = upload_http_json_upload_id(s_ctx.upload_id, sizeof(s_ctx.upload_id));
        int code = -1;
        (void)upload_http_json_int("code", &code);
        ESP_LOGD(TAG,"[UPLOAD] start parse: api_ok=%d code=%d id_ret=%d id=[%s]\n",
               api_ok, code, id_ret, s_ctx.upload_id);
        if ((api_ok != 0) || (id_ret != 0) || (s_ctx.upload_id[0] == '\0'))
        {
            ESP_LOGD(TAG,"[UPLOAD] start response body=%.400s\n", s_ctx.resp);
            ESP_LOGW("upload_http", "start parse failed (code=%d, len=%d): %.400s",
                     code, s_ctx.resp_len, s_ctx.resp);
            return UPLOAD_HTTP_ERR_RESPONSE;
        }
    }
    ESP_LOGD(TAG,"[UPLOAD] start ok, uploadId=%s\n", s_ctx.upload_id);
    return UPLOAD_HTTP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_upload_chunks
*    功能说明: 第 2 步——从数据源（source 为 NULL 时取日志明文流）按 1KB 分片循环读取并上传(带重试),按需生成 MD5。
*    形    参: source 自定义数据源回调，NULL 表示默认日志明文流
*    返 回 值: UPLOAD_HTTP_OK 或错误码。
*********************************************************************************************************
*/
static int8_t upload_http_upload_chunks(const upload_http_source_t *source)
{
    mbedtls_md_context_t md5_ctx;
    const mbedtls_md_info_t *md5_info = mbedtls_md_info_from_type(MBEDTLS_MD_MD5);
    unsigned char digest[16];
    bool md5_inited = false;
    bool stream_opened = false;
    int8_t ret = UPLOAD_HTTP_OK;
    uint32_t idx;
    uint32_t done = 0U;
    int read_len;
    int retry;
    int open_ret;

    if (source != NULL && source->open != NULL && source->read != NULL &&
        source->close != NULL && source->size != NULL)
    {
        open_ret = (source->open() == 0) ? 0 : -1;
    }
    else
    {
        open_ret = (log_open_pending_text_stream() == LOG_OK) ? 0 : -1;
        source = NULL;   /* 回调不齐时按默认日志流处理 */
    }
    if (open_ret != 0)
    {
        return UPLOAD_HTTP_ERR_FILE;
    }
    stream_opened = true;

    if (s_ctx.md5_enable)
    {
        mbedtls_md_init(&md5_ctx);
        if (md5_info == NULL ||
            mbedtls_md_setup(&md5_ctx, md5_info, 0) != 0 ||
            mbedtls_md_starts(&md5_ctx) != 0)
        {
            mbedtls_md_free(&md5_ctx);
            ret = UPLOAD_HTTP_ERR_PARAM;
            goto cleanup;
        }
        md5_inited = true;
    }

    for (idx = 0U; idx < s_ctx.total_chunks; idx++)
    {
        read_len = 0;
        if (source != NULL)
        {
            if (source->read(s_chunk, UPLOAD_HTTP_CHUNK_SIZE, &read_len) != 0 || read_len < 0)
            {
                ret = UPLOAD_HTTP_ERR_FILE;
                goto cleanup;
            }
        }
        else if (log_read_pending_text_stream(s_chunk, UPLOAD_HTTP_CHUNK_SIZE, &read_len) != LOG_OK)
        {
            ret = UPLOAD_HTTP_ERR_FILE;
            goto cleanup;
        }
        if (read_len == 0)
        {
            break;
        }

        if (md5_inited)
        {
            (void)mbedtls_md_update(&md5_ctx, s_chunk, (size_t)read_len);
        }

        for (retry = 0; retry < UPLOAD_HTTP_CHUNK_RETRY_MAX; retry++)
        {
            if (upload_http_post_chunk(idx, s_chunk, (uint16_t)read_len) == 0)
            {
                break;
            }
            if ((retry + 1) < UPLOAD_HTTP_CHUNK_RETRY_MAX)
            {
                vTaskDelay(50);
            }
        }
        if (retry >= UPLOAD_HTTP_CHUNK_RETRY_MAX)
        {
            ESP_LOGD(TAG,"[UPLOAD] chunk %lu/%lu FAILED (status=%d)\n",
                   (unsigned long)idx, (unsigned long)s_ctx.total_chunks, s_ctx.status);
            ret = (s_ctx.status == 0) ? UPLOAD_HTTP_ERR_SEND : UPLOAD_HTTP_ERR_STATUS;
            goto cleanup;
        }

        done++;
        ESP_LOGD(TAG,"[UPLOAD] chunk %lu/%lu OK (%lu bytes)\n",
               (unsigned long)(idx + 1U), (unsigned long)s_ctx.total_chunks, (unsigned long)read_len);
    }

    if (done != s_ctx.total_chunks)
    {
        ret = UPLOAD_HTTP_ERR_FILE;
        goto cleanup;
    }

    if (md5_inited)
    {
        (void)mbedtls_md_finish(&md5_ctx, digest);
        upload_http_md5_to_hex(digest, s_ctx.md5_hex);
    }

cleanup:
    if (md5_inited)
    {
        mbedtls_md_free(&md5_ctx);
    }
    if (stream_opened)
    {
        if (source != NULL)
        {
            source->close();
        }
        else
        {
            log_close_pending_text_stream();
        }
    }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_do_finish
*    功能说明: 第 3 步——POST finish(可选 md5),校验 code==200。
*    返 回 值: UPLOAD_HTTP_OK 或错误码。
*********************************************************************************************************
*/
static int8_t upload_http_do_finish(void)
{
    char query[UPLOAD_HTTP_QUERY_PATH_MAX];
    int n;
    int retry;

    if (s_ctx.md5_enable)
    {
        n = snprintf(query, sizeof(query), "%s?uploadId=%s&md5=%s",
                     UPLOAD_HTTP_PATH_FINISH, s_ctx.upload_id, s_ctx.md5_hex);
    }
    else
    {
        n = snprintf(query, sizeof(query), "%s?uploadId=%s",
                     UPLOAD_HTTP_PATH_FINISH, s_ctx.upload_id);
    }
    if ((n < 0) || (n >= (int)sizeof(query)))
    {
        return UPLOAD_HTTP_ERR_PARAM;
    }

    for (retry = 0; retry < UPLOAD_HTTP_CHUNK_RETRY_MAX; retry++)
    {
        if (upload_http_post_query(query) == 0)
        {
            return (upload_http_api_ok() == 0) ? UPLOAD_HTTP_OK : UPLOAD_HTTP_ERR_RESPONSE;
        }
        if ((retry + 1) < UPLOAD_HTTP_CHUNK_RETRY_MAX)
        {
            vTaskDelay(50);
        }
    }

    return (s_ctx.status == 0) ? UPLOAD_HTTP_ERR_RESPONSE : UPLOAD_HTTP_ERR_STATUS;
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_file_function_ex
*    功能说明: 通用 HTTP 三步分片上传入口(基于 esp_http_client): start -> chunk -> finish；
*              source 为 NULL 时上传日志明文流，否则上传自定义数据源；全程持互斥锁防止并发冲突。
*    形    参: request 上传请求; source 自定义数据源(可为 NULL);
*              http_status_code 输出最近一次 HTTP 状态码(可为 NULL)
*    返 回 值: UPLOAD_HTTP_OK 成功,其他为错误码。
*********************************************************************************************************
*/
int8_t upload_http_file_function_ex(const upload_http_request_t *request,
                                    const upload_http_source_t *source,
                                    int *http_status_code)
{
    uint32_t file_size = 0U;
    upload_param_t *param;
    int8_t ret;

    if (http_status_code != NULL)
    {
        *http_status_code = 0;
    }

    if ((request == NULL) ||
        (request->upload_file_name == NULL) || (request->upload_file_name[0] == '\0'))
    {
        return UPLOAD_HTTP_ERR_PARAM;
    }

    upload_http_session_lock();

    /* 每次上传前从系统配置同步最新 IP、端口 */
    upload_set_upload_addr();
    param = (upload_param_t *)upload_get_infor_function();

    /* 初始化会话上下文 */
    memset(&s_ctx, 0, sizeof(s_ctx));
    s_ctx.via_rndis = request->via_rndis;
    snprintf(s_ctx.host, sizeof(s_ctx.host), "%u.%u.%u.%u",
             (unsigned int)param->ip[0], (unsigned int)param->ip[1],
             (unsigned int)param->ip[2], (unsigned int)param->ip[3]);
    s_ctx.port = (uint16_t)param->port;
    s_ctx.file_name = request->upload_file_name;
    s_ctx.md5_enable = (request->finish_md5_enable != UPLOAD_HTTP_FINISH_MD5_DISABLE) ? 1U : 0U;

    /* 数据源总长度 -> 总分片数(至少 1 片) */
    if (source != NULL)
    {
        file_size = (source->size != NULL) ? source->size() : 0U;
        if (file_size == 0U)
        {
            upload_http_session_unlock();
            ESP_LOGD(TAG,"[UPLOAD] custom source size=0\n");
            return UPLOAD_HTTP_ERR_FILE;
        }
    }
    else if (log_get_pending_text_size(&file_size) != LOG_OK)
    {
        upload_http_session_unlock();
        ESP_LOGD(TAG,"[UPLOAD] get text size failed\n");
        return UPLOAD_HTTP_ERR_FILE;
    }
    s_ctx.total_chunks = (file_size + UPLOAD_HTTP_CHUNK_SIZE - 1U) / UPLOAD_HTTP_CHUNK_SIZE;
    if (s_ctx.total_chunks == 0U)
    {
        s_ctx.total_chunks = 1U;
    }
    ESP_LOGD(TAG,"[UPLOAD] server=%s:%u size=%lu chunks=%lu\n",
           s_ctx.host, s_ctx.port, (unsigned long)file_size, (unsigned long)s_ctx.total_chunks);

    ret = upload_http_do_start(request, file_size);
    ESP_LOGD(TAG,"[UPLOAD] step1 start ret=%d http_status=%d\n", ret, s_ctx.status);
    if (ret == UPLOAD_HTTP_OK)
    {
        ret = upload_http_upload_chunks(source);
        ESP_LOGD(TAG,"[UPLOAD] step2 chunks ret=%d http_status=%d\n", ret, s_ctx.status);
    }
    if (ret == UPLOAD_HTTP_OK)
    {
        ret = upload_http_do_finish();
        ESP_LOGD(TAG,"[UPLOAD] step3 finish ret=%d http_status=%d\n", ret, s_ctx.status);
    }

    ESP_LOGD(TAG,"[UPLOAD] final ret=%d http_status=%d\n", ret, s_ctx.status);

    if (http_status_code != NULL)
    {
        *http_status_code = s_ctx.status;
    }
    upload_http_session_unlock();
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: upload_http_file_function
*    功能说明: 日志 HTTP 三步分片上传入口（保持原接口不变，内部复用通用入口默认日志数据源）。
*    形    参: request 上传请求; http_status_code 输出最近一次 HTTP 状态码(可为 NULL)
*    返 回 值: UPLOAD_HTTP_OK 成功,其他为错误码。
*********************************************************************************************************
*/
int8_t upload_http_file_function(const upload_http_request_t *request,
                                 int *http_status_code)
{
    return upload_http_file_function_ex(request, NULL, http_status_code);
}
/******************************************  (END OF FILE) **********************************************/
