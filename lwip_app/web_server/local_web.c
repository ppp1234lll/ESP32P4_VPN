/*
*********************************************************************************************************
*    函 数 名: 本地 Web 配置与状态服务（esp_http_server）
*    功能说明: local_web.c（LWIP/web_server 入口：httpd 启停、EMBED_FILES 静态资源托管、REST 路由挂载）
*    形    参: V2.0
*    返 回 值: 本机 HTTP 服务启动/停止/状态查询，托管内嵌管理网页并提供 REST JSON API
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-26   --       基于 ESP-IDF esp_http_server 新建本地 Web 服务，监听 80 端口，
*                                      支持 /、/api/status、/api/config(GET/POST) 与重启/网络重连接口
*        V1.1    2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*        V1.2    2026-12-28   --       从 tasks/User 迁入独立组件 LWIP/web_server（对应参考 lwip_app/web_server
*                                     目录定位），仍基于 IDF 官方 esp_http_server 实现，接口签名不变
*        V2.0    2026-12-28   --       ESP32 风格完整改造：静态前端资源（HTML/CSS/JS）改由 CMake EMBED_FILES 内嵌
*                                     固件并从 flash 直接托管；业务接口全面切换为 web_api.c 的 REST JSON API
*                                     （弃用单片机 .shtml SSI/.cgi 查询串方案）；max_uri_handlers 提升至 36，
*                                     httpd 栈扩至 12KB，保留 local_web_start/stop/is_running 签名不变
*        V2.3    2026-12-28   --       挂载 GET /api/modem/flow（4G 全流程展示），MAX_URI 提至 45
*        V2.2    2026-12-28   --       挂载 web_param_api.c 全参数对齐接口（单片机 21 页全部参数），MAX_URI 提至 44
*        V2.1    2026-12-28   --       静态资源路由增加 /web_style.css、/web_app.js（与源文件名一致），配合 HTML 相对
*                                     路径引用，支持在电脑上直接双击 web_index.html 预览样式；MAX_URI 提至 40
*        V2.4    2026-12-29   --       治理 httpd 单线程被慢/半截连接长时间阻塞导致整站无响应：recv_wait_timeout
*                                     10s->3s、send_wait_timeout 10s->5s，开启 TCP KeepAlive（30s/10s/3 次）
*                                     自动回收异常断开残留的死会话 socket
*        V2.5    2027-01-01   --       新增 4 条 OTA 路由（/api/ota、/api/ota/upload、/api/ota/url、/api/ota/cancel），
*                                     LOCAL_WEB_MAX_URI 45 -> 52
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"
#include "local_web.h"
#include "web_api.h"
#include "web_param_api.h"
#include "esp_http_server.h"
#include "esp_log.h"

#define LOCAL_WEB_PORT          80
#define LOCAL_WEB_STACK         12288       /* httpd 任务栈（字节）：覆盖 JSON 解析与 SNMP 临时副本 */
#define LOCAL_WEB_MAX_URI       52          /* 静态 6 + REST API 32 + 全参数对齐 3 = 41 条，预留 11 条 */

static const char *const TAG = "local_web";
static httpd_handle_t s_httpd = NULL;

/* CMake EMBED_FILES 生成符号：IDF target_add_binary_data 仅按文件名（非目录）生成 _binary_<name>_start/end */
extern const uint8_t web_index_html_start[] asm("_binary_web_index_html_start");
extern const uint8_t web_index_html_end[]   asm("_binary_web_index_html_end");
extern const uint8_t web_app_js_start[]     asm("_binary_web_app_js_start");
extern const uint8_t web_app_js_end[]       asm("_binary_web_app_js_end");
extern const uint8_t web_style_css_start[]  asm("_binary_web_style_css_start");
extern const uint8_t web_style_css_end[]    asm("_binary_web_style_css_end");

/*
*********************************************************************************************************
*    函 数 名: web_serve_embedded
*    功能说明: 将 EMBED_FILES 链接进固件的只读资源原样发送（按精确长度，不依赖 NUL 结尾）
*    形    参: req HTTP 请求句柄, start/end 资源起止符号, mime Content-Type
*    返 回 值: esp_err_t
*********************************************************************************************************
*/
static esp_err_t web_serve_embedded(httpd_req_t *req, const uint8_t *start, const uint8_t *end, const char *mime)
{
    httpd_resp_set_type(req, mime);
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, (const char *)start, (int)(end - start));
}

static esp_err_t web_root_get(httpd_req_t *req)
{
    return web_serve_embedded(req, web_index_html_start, web_index_html_end, "text/html; charset=utf-8");
}

static esp_err_t web_app_js_get(httpd_req_t *req)
{
    return web_serve_embedded(req, web_app_js_start, web_app_js_end, "application/javascript; charset=utf-8");
}

static esp_err_t web_style_css_get(httpd_req_t *req)
{
    return web_serve_embedded(req, web_style_css_start, web_style_css_end, "text/css; charset=utf-8");
}

static esp_err_t web_favicon_get(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

/*
*********************************************************************************************************
*    函 数 名: local_web_start
*    功能说明: 启动本地 Web 服务器并注册静态资源与 REST API（幂等）
*    形    参: 无
*    返 回 值: ESP_OK 成功或已启动，其它 esp_err_t 失败
*********************************************************************************************************
*/
esp_err_t local_web_start(void)
{
    if (s_httpd != NULL) return ESP_OK;

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = LOCAL_WEB_PORT;
    cfg.stack_size = LOCAL_WEB_STACK;
    cfg.max_uri_handlers = LOCAL_WEB_MAX_URI;
    cfg.lru_purge_enable = true;
    /* httpd 为单线程串行处理会话：半截请求头/慢客户端会独占 recv_wait_timeout 时长。
     * 缩短读超时避免个别慢连接长时间拖死全站；写超时 5s 防止慢速接收端长期占用。 */
    cfg.recv_wait_timeout = 3;
    cfg.send_wait_timeout = 5;
    /* 开启 TCP KeepAlive 回收对端异常断开（无 RST/FIN）残留的半开连接 */
    cfg.keep_alive_enable = true;
    cfg.keep_alive_idle = 30;
    cfg.keep_alive_interval = 10;
    cfg.keep_alive_count = 3;
    /* 默认 HTTPD_DEFAULT_CONFIG 绑定 0.0.0.0，有线网口及 4G 隧道转发本机 Web 均可访问 */

    esp_err_t ret = httpd_start(&s_httpd, &cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(ret));
        s_httpd = NULL;
        return ret;
    }

    static const httpd_uri_t s_assets[] = {
        { .uri = "/",              .method = HTTP_GET, .handler = web_root_get,     .user_ctx = NULL },
        { .uri = "/web_app.js",    .method = HTTP_GET, .handler = web_app_js_get,   .user_ctx = NULL },
        { .uri = "/web_style.css", .method = HTTP_GET, .handler = web_style_css_get, .user_ctx = NULL },
        { .uri = "/app.js",        .method = HTTP_GET, .handler = web_app_js_get,   .user_ctx = NULL },
        { .uri = "/style.css",     .method = HTTP_GET, .handler = web_style_css_get, .user_ctx = NULL },
        { .uri = "/favicon.ico",   .method = HTTP_GET, .handler = web_favicon_get,   .user_ctx = NULL },
    };
    for (size_t i = 0; i < sizeof(s_assets) / sizeof(s_assets[0]); i++) {
        ret = httpd_register_uri_handler(s_httpd, &s_assets[i]);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "register asset %s failed: %s", s_assets[i].uri, esp_err_to_name(ret));
            httpd_stop(s_httpd);
            s_httpd = NULL;
            return ret;
        }
    }

    ret = web_api_register(s_httpd);
    if (ret == ESP_OK) {
        ret = web_param_api_register(s_httpd);
    }
    if (ret != ESP_OK) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
        return ret;
    }

    ESP_LOGI(TAG, "HTTP server started on port %d (embedded UI + REST API)", LOCAL_WEB_PORT);
    return ESP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: local_web_stop
*    功能说明: 停止本地 Web 服务器并清理会话（幂等）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void local_web_stop(void)
{
    if (s_httpd != NULL) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
    }
    web_api_session_clear();
}

/*
*********************************************************************************************************
*    函 数 名: local_web_is_running
*    功能说明: 查询本地 Web 服务器是否运行中
*    形    参: 无
*    返 回 值: true 运行中，false 未启动
*********************************************************************************************************
*/
bool local_web_is_running(void)
{
    return (s_httpd != NULL);
}

/******************************************  (END OF FILE) **********************************************/
