/*
*********************************************************************************************************
*    函 数 名: HTTP OTA 升级业务与请求实现
*    功能说明: update_http.c（基于 ESP-IDF 内置 esp_http_client / http_client 组件）
*    形    参: V2.1
*    返 回 值: info.txt 版本探测、crc.bin HEAD 长度查询、Range 单块下载重试、标准 Demo.bin URL 流式下载
*    修改记录 :
*        V1.0    2026-12-26   --       移植 HTTP OTA 传输实现并适配 lwIP v6 与 ML353 MIP 通道
*        V1.1    2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h
*        V2.0    2026-12-29   --       手写 HTTP 组包/响应解析与 BSD socket 全部替换为
*                                      esp_http_client + http_client 封装
*        V2.1    2027-01-01   --       修复重试缺陷：单块下载函数不再清零 section_current，CRC/网络错误可从失败块
*                                     原偏移续传；版本号兼容纯 SOFT_NO_STR 或 HARD_NO_STR-SOFT_NO_STR；
*                                     新增 http_update_url_bin_download 直接流式拉取标准 Demo.bin（HTTP 200）
*        V2.2    2027-01-01   --       http_update_chack_version 新增 http_update_normalize_info_json 原地预处理：
*                                     兼容线上服务器单片机 info.txt 使用分号 ';' 分隔字段及末尾 '";}' 的非标准
*                                     JSON 格式（如 {"version":"...";"url":"...";}），标准逗号格式同样支持
*********************************************************************************************************
*/
#include "update_http.h"
#include "update.h"
#include "main.h"
#include "http_client.h"
#include "cJSON.h"
#include "esp_log.h"
#include "bsp_wdt.h"

static const char *TAG_UPDATE_HTTP = "update_http";

/* 全局 HTTP 升级参数结构体，保存升级过程中所有状态信息 */
struct IAPStruct sg_http_update_param = {0};

/* 响应体缓冲（esp_http_client 已完成 HTTP 头解析，此处仅存 Body） */
#define UPDATE_HTTP_BODY_MAX        (8 * 1024)
static unsigned char s_http_body[UPDATE_HTTP_BODY_MAX + 1];
static unsigned int s_http_body_len = 0;

/*
*********************************************************************************************************
*    函 数 名: http_update_resp_on_data
*    功能说明: 响应体流式接收回调，追加到 s_http_body
*    形    参: ctx  未使用
*              data 响应体分片
*              len  分片长度
*    返 回 值: 0 成功，-1 缓冲溢出
*********************************************************************************************************
*/
static int http_update_resp_on_data(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    if ((size_t)s_http_body_len + len > UPDATE_HTTP_BODY_MAX)
    {
        ESP_LOGW(TAG_UPDATE_HTTP, "response body overflow (%u+%u)",
                 (unsigned)s_http_body_len, (unsigned)len);
        return -1;
    }
    memcpy(s_http_body + s_http_body_len, data, len);
    s_http_body_len += (unsigned int)len;
    s_http_body[s_http_body_len] = '\0';
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: http_update_reset_body
*    功能说明: 重置响应体缓冲
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void http_update_reset_body(void)
{
    s_http_body_len = 0;
    s_http_body[0] = '\0';
}

/*
*********************************************************************************************************
*    函 数 名: http_update_chack_version
*    功能说明: 解析 info.txt 响应体，比对版本号并提取升级包 URL
*    形    参: 无
*    返 回 值:  0    版本一致，无需升级
*               1    版本不一致，需要升级
*              -1    未找到合法 "version" 字段
*              -4    未找到合法 "url" 字段
*    备    注: version 支持 "HARD_NO_STR-SOFT_NO_STR" 或纯 "SOFT_NO_STR" 两种写法；
*              兼容正式服务器单片机 info.txt 的分号分隔与末尾分号写法：
*              {"version":"H-S";"url":"http://...";}（标准逗号 JSON 同样支持）
*********************************************************************************************************
*/
static void http_update_normalize_info_json(void)
{
    size_t r = 0, w = 0;
    bool in_str = false, esc = false;

    while (r < s_http_body_len)
    {
        char c = (char)s_http_body[r++];
        if (in_str)
        {
            s_http_body[w++] = (uint8_t)c;
            if (esc) { esc = false; }
            else if (c == '\\') { esc = true; }
            else if (c == '"') { in_str = false; }
            continue;
        }
        if (c == '"') { in_str = true; s_http_body[w++] = (uint8_t)c; continue; }
        if (c == ';') { c = ','; }
        if (c == ',')
        {
            /* 丢弃紧邻 } 或 ] 之前的逗号（兼容 ";}" 产生的尾逗号） */
            size_t k = r;
            while (k < s_http_body_len &&
                   (s_http_body[k] == ' ' || s_http_body[k] == '\t' ||
                    s_http_body[k] == '\r' || s_http_body[k] == '\n')) { k++; }
            if (k < s_http_body_len && (s_http_body[k] == '}' || s_http_body[k] == ']')) { continue; }
        }
        s_http_body[w++] = (uint8_t)c;
    }
    s_http_body[w] = '\0';
    s_http_body_len = (unsigned int)w;
}

int http_update_chack_version(void)
{
    http_update_normalize_info_json();
    cJSON *root = cJSON_ParseWithLength((const char *)s_http_body, s_http_body_len);
    cJSON *ver = root ? cJSON_GetObjectItemCaseSensitive(root, "version") : NULL;
    cJSON *url = root ? cJSON_GetObjectItemCaseSensitive(root, "url") : NULL;
    char dev_string[64] = {0};
    int ret;

    if (!cJSON_IsString(ver) || ver->valuestring == NULL || ver->valuestring[0] == '\0' ||
        strlen(ver->valuestring) >= sizeof(sg_http_update_param.update_version))
    {
        cJSON_Delete(root);
        return(-1);
    }
    if (!cJSON_IsString(url) || url->valuestring == NULL || url->valuestring[0] == '\0' ||
        strlen(url->valuestring) >= sizeof(sg_http_update_param.update_url))
    {
        cJSON_Delete(root);
        return(-4);
    }

    memset(sg_http_update_param.update_version, 0, sizeof(sg_http_update_param.update_version));
    strcpy(sg_http_update_param.update_version, ver->valuestring);
    memset(sg_http_update_param.update_url, 0, sizeof(sg_http_update_param.update_url));
    strcpy(sg_http_update_param.update_url, url->valuestring);
    cJSON_Delete(root);

    snprintf(dev_string, sizeof(dev_string), "%s-%s", HARD_NO_STR, SOFT_NO_STR);

    /* 与完整硬件-软件版本号或纯软件版本号一致均视为无需升级 */
    ret = strcmp(dev_string, sg_http_update_param.update_version);
    if (ret != 0 && strcmp(SOFT_NO_STR, sg_http_update_param.update_version) == 0) { ret = 0; }
    return (ret != 0) ? 1 : 0;
}

/*
*********************************************************************************************************
*    函 数 名: http_update_get_url
*    功能说明: 解析升级 URL，提取主机地址、端口号和文件路径
*    形    参: 无
*    返 回 值:  0  成功
*              -1  不支持 HTTPS
*              -2  无端口号且无 '/' 分隔符
*              -3/-4 主机名过长
*              -5  端口号非法
*              -6  带端口号时缺少路径 '/'
*              -8  路径长度异常
*    备    注: 支持格式: http://host:port/path 或 http://host/path
*********************************************************************************************************
*/
int http_update_get_url(void)
{
    char *scan_pt = NULL;
    char *pt1, *pt2;
    unsigned int len = 0, port_val = 0;
    update_param_t *updateparam = NULL;

    /* 跳过协议前缀 http:// (不支持 https) */
    if (!strncmp(sg_http_update_param.update_url, "http://", 7)) { scan_pt = sg_http_update_param.update_url + 7; }
    else if (!strncmp(sg_http_update_param.update_url, "https://", 8)) { return(-1); }
    else { scan_pt = sg_http_update_param.update_url; }

    pt1 = scan_pt;
    pt2 = strchr(pt1, ':');
    if (!pt2)  /* 无端口号，使用默认端口80 */
    {
        pt2 = strchr(pt1, '/');
        if (!pt2) { return(-2); }

        len = (unsigned int)(pt2 - pt1);
        if (!len)  /* 主机名为空，使用默认服务器 IP */
        {
            updateparam = update_get_infor_data_function();
            snprintf(sg_http_update_param.http_host, sizeof(sg_http_update_param.http_host),
                     "%d.%d.%d.%d", updateparam->ip[0], updateparam->ip[1],
                     updateparam->ip[2], updateparam->ip[3]);
        }
        else
        {
            if (len >= sizeof(sg_http_update_param.http_host)) { return(-3); }
            memset(sg_http_update_param.http_host, 0, sizeof(sg_http_update_param.http_host));
            memcpy(sg_http_update_param.http_host, pt1, len);
        }

        sg_http_update_param.http_port = 80;
        scan_pt = pt2;
    }
    else  /* 有端口号 */
    {
        len = (unsigned int)(pt2 - pt1);
        if (!len)
        {
            updateparam = update_get_infor_data_function();
            snprintf(sg_http_update_param.http_host, sizeof(sg_http_update_param.http_host),
                     "%d.%d.%d.%d", updateparam->ip[0], updateparam->ip[1],
                     updateparam->ip[2], updateparam->ip[3]);
        }
        else
        {
            if (len >= sizeof(sg_http_update_param.http_host)) { return(-4); }
            memset(sg_http_update_param.http_host, 0, sizeof(sg_http_update_param.http_host));
            memcpy(sg_http_update_param.http_host, pt1, len);
        }

        port_val = (unsigned int)atoi(pt2 + 1);
        if (!port_val || (port_val >= 0xFFFF)) { return(-5); }
        sg_http_update_param.http_port = (unsigned short)port_val;

        pt1 = strchr(pt2 + 1, '/');
        if (!pt1) { return(-6); }
        scan_pt = pt1;
    }

    /* 保存 URL 路径部分 */
    pt1 = scan_pt;
    len = (unsigned int)strlen(pt1);
    if (!len || (len >= sizeof(sg_http_update_param.http_url))) { return(-8); }
    memset(sg_http_update_param.http_url, 0, sizeof(sg_http_update_param.http_url));
    memcpy(sg_http_update_param.http_url, pt1, len);

    return(0);
}

/*
*********************************************************************************************************
*    函 数 名: http_update_get_crc_bin_size
*    功能说明: 根据 HEAD Content-Length 计算分块参数
*    形    参: file_size  输出 文件总大小
*    返 回 值:  0  成功
*              -3  文件大小不是 UPDATE_CHUNK_SIZE 的整数倍
*********************************************************************************************************
*/
int http_update_get_crc_bin_size(unsigned int *file_size)
{
    unsigned int len = s_http_body_len;

    if (file_size) { (*file_size) = len; }

    /* 计算分块参数：每块数据 UPDATE_CHUNK_SIZE-2 字节 + 末尾 2 字节 CRC16 */
    sg_http_update_param.crcfile_length = len;
    sg_http_update_param.section_len = (UPDATE_CHUNK_SIZE - 2);
    if (len % UPDATE_CHUNK_SIZE) { return(-3); }

    sg_http_update_param.section_total = (uint16_t)(len / UPDATE_CHUNK_SIZE);
    sg_http_update_param.section_current = 0;
    return(0);
}

/*
*********************************************************************************************************
*    函 数 名: http_update_parse_crc_bin_data
*    功能说明: 校验当前 s_http_body 单个 crc.bin 分块的 CRC16 并写入 OTA 目标分区
*    形    参: 无
*    返 回 值:  0   本分块成功
*              -3  分块长度异常
*              -5  CRC16 校验失败（需重试当前分块）
*              -6  写分区失败
*********************************************************************************************************
*/
int http_update_parse_crc_bin_data(void)
{
    unsigned char *body_pt = s_http_body;
    uint16_t count_crc = 0, section_crc = 0;

    if (s_http_body_len != UPDATE_CHUNK_SIZE) { return(-3); }

    /* CRC16 校验：计算数据体 CRC 并与包尾 2 字节（大端）比对 */
    count_crc = CRC16_MODBUS(body_pt, (UPDATE_CHUNK_SIZE - 2));
    section_crc = (uint16_t)((body_pt[UPDATE_CHUNK_SIZE - 2] << 8) | body_pt[UPDATE_CHUNK_SIZE - 1]);
    if (count_crc != section_crc) { return(-5); }

    /* 写入 ESP32-P4 下一个 OTA 分区（顺序偏移由 update_ota_write_chunk 校验） */
    if (update_ota_write_chunk(body_pt, sg_http_update_param.section_current,
                             sg_http_update_param.section_len) != 0) { return(-6); }

    (sg_http_update_param.section_current)++;
    return(0);
}

/*
*********************************************************************************************************
*    函 数 名: http_update_get_info_txt
*    功能说明: 通过 http_client 获取 /<HARD_NO_STR>/info.txt 并解析版本号/升级 URL
*    形    参: via_rndis        false=有线，true=4G RNDIS
*              server_ipaddr 升级服务器 IP
*              server_port   升级服务器端口
*    返 回 值:  0 版本一致无需升级；1 有新版可升级；负值传输或解析错误
*********************************************************************************************************
*/
int http_update_get_info_txt(bool via_rndis, ip_addr_t *server_ipaddr, uint16_t server_port)
{
    http_client_req_t req = {0};
    char host[24] = {0};
    char path[96] = {0};
    int status = 0;
    int ret;

    if (server_ipaddr == NULL) { return(-1); }
    snprintf(host, sizeof(host), "%s", ipaddr_ntoa(server_ipaddr));
    snprintf(path, sizeof(path), "/%s/info.txt", HARD_NO_STR);

    http_update_reset_body();
    req.host = host;
    req.port = server_port;
    req.path = path;
    req.method = HTTP_METHOD_GET;
    req.via_rndis = via_rndis;
    req.timeout_ms = 10000;
    req.on_data = http_update_resp_on_data;
    req.out_status = &status;

    if (http_client_request(&req) != 0 || status != 200)
    {
        ESP_LOGW(TAG_UPDATE_HTTP, "info.txt request failed (http=%d)", status);
        update_ota_report_error(UPDATE_ERR_HTTP, "info.txt HTTP request failed");
        return(-3);
    }

    ret = http_update_chack_version();
    if (ret < 0)
    {
        ESP_LOGW(TAG_UPDATE_HTTP, "info.txt JSON invalid (ret=%d)", ret);
        update_ota_report_error(UPDATE_ERR_FORMAT, "info.txt JSON version/url invalid");
        return(-5);
    }
    if (ret == 1 && http_update_get_url() != 0)
    {
        ESP_LOGW(TAG_UPDATE_HTTP, "info.txt url invalid: %s", sg_http_update_param.update_url);
        update_ota_report_error(UPDATE_ERR_URL, "info.txt url parse failed (http only)");
        return(-6);
    }
    return(ret);
}

/*
*********************************************************************************************************
*    函 数 名: http_update_get_crc_bin_file_size
*    功能说明: 通过 HEAD 请求查询 crc.bin 文件大小并计算分块数
*    形    参: via_rndis  false=有线，true=4G RNDIS
*    返 回 值: 0 成功，负值失败
*********************************************************************************************************
*/
int http_update_get_crc_bin_file_size(bool via_rndis)
{
    http_client_req_t req = {0};
    int status = 0;
    int content_len = 0;

    http_update_reset_body();
    req.host = sg_http_update_param.http_host;
    req.port = sg_http_update_param.http_port;
    req.path = sg_http_update_param.http_url;
    req.method = HTTP_METHOD_HEAD;
    req.via_rndis = via_rndis;
    req.timeout_ms = 10000;
    req.on_data = http_update_resp_on_data;
    req.out_status = &status;
    req.out_content_length = &content_len;

    if (http_client_request(&req) != 0 || status != 200 || content_len <= 0)
    {
        ESP_LOGW(TAG_UPDATE_HTTP, "HEAD crc.bin failed (http=%d len=%d)", status, content_len);
        update_ota_report_error(UPDATE_ERR_HTTP, "HEAD crc.bin failed");
        return(-5);
    }
    /* HEAD 响应无 Body，以 Content-Length 作为文件大小供分块计算 */
    s_http_body_len = (unsigned int)content_len;
    if (http_update_get_crc_bin_size(NULL) < 0)
    {
        update_ota_report_error(UPDATE_ERR_SIZE, "crc.bin size not aligned to block");
        return(-7);
    }
    return(0);
}

/*
*********************************************************************************************************
*    函 数 名: http_update_get_crc_bin_file_data
*    功能说明: 下载“当前 section_current 这一块”crc.bin（Range 请求），校验 CRC16 并顺序写入 OTA 分区。
*              本函数不清零 section_current，调用方可在 CRC/网络失败时直接重试本块而保持 Flash 偏移一致。
*    形    参: via_rndis  false=有线，true=4G RNDIS
*    返 回 值:  0  当前块成功写入（section_current 已加 1）
*               1  CRC 校验失败，可重试当前块
*              -1  链路异常/超时或块长度不足，可重试当前块
*              -2  其它致命错误（非 206 响应或 Flash 写入失败）
*********************************************************************************************************
*/
int http_update_get_crc_bin_file_data(bool via_rndis)
{
    http_client_req_t req = {0};
    char range[48] = {0};
    int status = 0;
    int ret;

    if (update_ota_is_cancelled())
    {
        update_ota_report_error(UPDATE_ERR_CANCEL, "cancelled");
        return(-2);
    }
    if (sg_http_update_param.section_current >= sg_http_update_param.section_total) { return(0); }

    uint32_t start = (uint32_t)sg_http_update_param.section_current * UPDATE_CHUNK_SIZE;
    uint32_t end = start + UPDATE_CHUNK_SIZE - 1;

    snprintf(range, sizeof(range), "bytes=%lu-%lu",
             (unsigned long)start, (unsigned long)end);

    http_update_reset_body();
    req.host = sg_http_update_param.http_host;
    req.port = sg_http_update_param.http_port;
    req.path = sg_http_update_param.http_url;
    req.method = HTTP_METHOD_GET;
    req.range = range;
    req.via_rndis = via_rndis;
    req.timeout_ms = 10000;
    req.on_data = http_update_resp_on_data;
    req.out_status = &status;

    if (http_client_request(&req) != 0) { return(-1); }
    if (status != 206)
    {
        ESP_LOGW(TAG_UPDATE_HTTP, "Range request got HTTP %d (server must support Range)", status);
        update_ota_report_error(UPDATE_ERR_HTTP, "Range HTTP status != 206");
        return(-2);
    }

    ret = http_update_parse_crc_bin_data();
    if (ret == -5) { return(1); }
    if (ret == -3) { return(-1); }
    if (ret != 0) { return(-2); }
    return(0);
}

/* ---------------- 标准 Demo.bin HTTP URL 流式直写 ---------------- */

typedef struct
{
    int *status_ptr;        /* 指向 http_client_request 的 out_status，收 Body 前已填充 */
    int content_len;        /* HTTP Content-Length，chunked 时为负/0 */
    bool via_rndis;         /* true=4G RNDIS 通道 */
    bool begun;             /* 已开启 OTA 写会话 */
    uint32_t rx_bytes;      /* 已接收并写入的固件字节数 */
    uint32_t last_log;      /* 上次打印日志时的字节数 */
    bool fatal_err;         /* 回调内已产生写 Flash/参数错误并上报，外层不再覆盖原因 */
} url_bin_ctx_t;

/*
*********************************************************************************************************
*    函 数 名: http_update_url_parse
*    功能说明: 解析 http://host[:port]/path URL 为主机、端口、路径
*    形    参: url 输入 URL；host/host_size 输出主机；port 输出端口；path/path_size 输出路径
*    返 回 值: 0 成功，-1 非法或不支持 https
*********************************************************************************************************
*/
static int http_update_url_parse(const char *url, char *host, size_t host_size,
                                 uint16_t *port, char *path, size_t path_size)
{
    if (url == NULL || host == NULL || port == NULL || path == NULL) { return(-1); }
    if (strncmp(url, "http://", 7) != 0) { return(-1); }

    const char *p = url + 7;
    const char *slash = strchr(p, '/');
    const char *colon = strchr(p, ':');
    size_t host_len;

    if (slash == NULL) { return(-1); }
    if (colon != NULL && colon < slash)
    {
        host_len = (size_t)(colon - p);
        unsigned long pv = 0;
        const char *c = colon + 1;
        if (c == slash) { return(-1); }
        while (c < slash)
        {
            if (*c < '0' || *c > '9') { return(-1); }
            pv = pv * 10UL + (unsigned long)(*c - '0');
            if (pv > 65535UL) { return(-1); }
            c++;
        }
        if (pv == 0) { return(-1); }
        *port = (uint16_t)pv;
    }
    else
    {
        host_len = (size_t)(slash - p);
        *port = 80;
    }

    if (host_len == 0 || host_len >= host_size) { return(-1); }
    size_t path_len = strlen(slash);
    if (path_len == 0 || path_len >= path_size) { return(-1); }

    memcpy(host, p, host_len);
    host[host_len] = '\0';
    memcpy(path, slash, path_len + 1);
    return(0);
}

/*
*********************************************************************************************************
*    函 数 名: http_update_url_on_data
*    功能说明: HTTP 200 响应体流式回调：首包开启下一个 OTA 分区，后续数据块直接 esp_ota_write
*    形    参: vctx 上下文；data 数据块；len 长度
*    返 回 值: 0 继续接收，-1 中止本次 HTTP 接收
*********************************************************************************************************
*/
static int http_update_url_on_data(void *vctx, const uint8_t *data, size_t len)
{
    url_bin_ctx_t *ctx = (url_bin_ctx_t *)vctx;

    if (ctx->status_ptr == NULL || *ctx->status_ptr != 200) { return(-1); }
    if (update_ota_is_cancelled())
    {
        update_ota_report_error(UPDATE_ERR_CANCEL, "cancelled");
        return(-1);
    }

    if (!ctx->begun)
    {
        size_t expect = (ctx->content_len > 0) ? (size_t)ctx->content_len : 0U;
        if (update_ota_begin_stream(expect, UPDATE_MODE_URL, ctx->via_rndis) != ESP_OK)
        {
            ctx->fatal_err = true;
            return(-1);
        }
        ctx->begun = true;
    }

    if (update_ota_write_stream(data, len) != ESP_OK)
    {
        ctx->fatal_err = true;
        return(-1);
    }

    ctx->rx_bytes += (uint32_t)len;
    if (ctx->rx_bytes - ctx->last_log >= (128U * 1024U))
    {
        ctx->last_log = ctx->rx_bytes;
        ESP_LOGI(TAG_UPDATE_HTTP, "URL OTA received/written %lu bytes",
                 (unsigned long)ctx->rx_bytes);
    }
    wdt_feed();
    return(0);
}

/*
*********************************************************************************************************
*    函 数 名: http_update_url_bin_download
*    功能说明: 从 http:// URL 一次性流式下载标准 Demo.bin 到下一个 OTA 分区并校验切换启动项（不自动重启）
*    形    参: url 完整 http:// 地址；via_rndis false=有线，true=4G RNDIS
*    返 回 值: 0 成功（已 esp_ota_end 校验并 esp_ota_set_boot_partition），-1 失败（已 abort，不影响原分区）
*********************************************************************************************************
*/
int http_update_url_bin_download(const char *url, bool via_rndis)
{
    http_client_req_t req = {0};
    char host[64] = {0};
    char path[400] = {0};
    uint16_t port = 80;
    int status = 0;
    int content_len = 0;

    if (http_update_url_parse(url, host, sizeof(host), &port, path, sizeof(path)) != 0)
    {
        update_ota_report_error(UPDATE_ERR_URL, "invalid URL (require http://host[:port]/path)");
        return(-1);
    }

    ESP_LOGI(TAG_UPDATE_HTTP, "URL OTA start: http://%s:%u%s (via_rndis=%d)",
             host, (unsigned)port, path, via_rndis ? 1 : 0);

    url_bin_ctx_t ctx = {0};
    ctx.status_ptr = &status;
    ctx.via_rndis = via_rndis;
    ctx.content_len = 0;

    req.host = host;
    req.port = port;
    req.path = path;
    req.method = HTTP_METHOD_GET;
    req.via_rndis = via_rndis;
    req.timeout_ms = 20000;
    req.on_data = http_update_url_on_data;
    req.ctx = &ctx;
    req.out_status = &status;
    req.out_content_length = &ctx.content_len;

    int ret = http_client_request(&req);
    content_len = ctx.content_len;  /* http_client_request 在读 Body 前已填充 Content-Length */
    if (status != 200)
    {
        ESP_LOGW(TAG_UPDATE_HTTP, "URL OTA failed: HTTP status %d", status);
        if (!ctx.fatal_err)
        {
            update_ota_report_error(UPDATE_ERR_HTTP, "URL download HTTP status != 200");
        }
        update_ota_abort();
        return(-1);
    }
    if (ret != 0 || !ctx.begun)
    {
        ESP_LOGW(TAG_UPDATE_HTTP, "URL OTA failed: http ret=%d begun=%d fatal=%d",
                 ret, ctx.begun ? 1 : 0, ctx.fatal_err ? 1 : 0);
        if (!ctx.fatal_err)
        {
            update_ota_report_error(UPDATE_ERR_NET, "URL stream aborted or connection closed");
        }
        update_ota_abort();
        return(-1);
    }
    if (content_len > 0 && ctx.rx_bytes != (uint32_t)content_len)
    {
        ESP_LOGW(TAG_UPDATE_HTTP, "URL OTA size mismatch: got %lu expect %d",
                 (unsigned long)ctx.rx_bytes, content_len);
        update_ota_report_error(UPDATE_ERR_SIZE, "URL download truncated size mismatch");
        update_ota_abort();
        return(-1);
    }

    if (update_ota_end_stream(true) != ESP_OK)
    {
        update_ota_report_error(UPDATE_ERR_VERIFY, "esp_ota_end/set_boot failed");
        update_ota_abort();
        return(-1);
    }

    ESP_LOGI(TAG_UPDATE_HTTP, "URL OTA verified OK, total %lu bytes, boot partition switched",
             (unsigned long)ctx.rx_bytes);
    return(0);
}

/*
*********************************************************************************************************
*    函 数 名: http_update_success_reboot
*    功能说明: 升级成功后写入 Boot 参数并重启系统（不返回）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void http_update_success_reboot(void)
{
    update_ota_finish_and_reboot(sg_http_update_param.section_total, sg_http_update_param.section_len);
}

/*
*********************************************************************************************************
*    函 数 名: http_update_failed
*    功能说明: 升级失败时中止未完成的写会话，写入失败状态到 NVS Boot 参数区（供平台/重启后查询）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void http_update_failed(void)
{
    struct BOOT_UPDATE_PARAM p = {0};
    p.is_update = 0;
    p.section_count = 0;
    p.section_size = 0;
    p.update_status = UPDATE_FAILED;
    update_ota_abort();
    update_write_boot_param(&p);
}

/*
*********************************************************************************************************
*    函 数 名: http_update_clear_param
*    功能说明: 清除 Boot 参数区升级标记，恢复为无升级状态
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void http_update_clear_param(void)
{
    struct BOOT_UPDATE_PARAM p = {0};
    p.is_update = 0;
    p.section_count = 0;
    p.section_size = 0;
    p.update_status = UPDATE_NONE;
    update_write_boot_param(&p);
}
/******************************************  (END OF FILE) **********************************************/
