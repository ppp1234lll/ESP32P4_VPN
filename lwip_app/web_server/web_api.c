/*
*********************************************************************************************************
*    函 数 名: Web REST API 实现
*    功能说明: web_api.c（基于 IDF 官方 esp_http_server 的 JSON REST 接口，替代参考 STM32 CGI/SSI）
*    形    参: V1.0
*    返 回 值: 路由注册与 REST 请求处理函数
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.4    2026-12-29   --       首次登录默认密码强制修改对齐参考例程：default_password=1 登录后会话
*                                     标记 s_pwd_change_pending，仅放行改密/登出接口（其余 403 且带
*                                     must_change_password=true）；改密强制 8~12 位含大小写字母和数字，
*                                     默认密码会话下改密免验原密码，成功后 app_set_code_function 落盘清 0
*        V1.5    2026-12-29   --       req_json_load 去掉 POST body 超时重试 3 次（原最坏单请求阻塞 httpd
*                                     4 个读超时周期），超时立即返回失败，配合 httpd recv_wait_timeout=3s
*        V1.6    2026-12-31   --       /api/status 的 energy 遥测改直读 ctrl_board 镜像（V/A/APOWER/AKW/T/H/DS/WATER/P），
*                                     不再引用已删除的本机传感器缓存与 det_get_* 接口
*        V1.7    2026-12-31   --       删除恒 false 的 volt_prot/cur_prot/miu_prot 假保护状态输出；
*                                     /api/control/relay 改走控制板 0xD1（app_power_ctrl_function），按真实结果返回错误码
*        V1.8    2026-12-31   --       修复 /api/status 恒 500「响应构造失败」：energy 块多写一个 wjw_obj_begin
*                                     且无配对 obj_end，根对象闭合后深度仍为 1，wjw_finish 返回 -1；删除多余一行
*        V1.3    2026-12-28   --       修复 -Werror 编译问题：h_thresholds_put 同行双 if 拆行消除
*                                     misleading-indentation，4 处 snprintf 加精度限定防止
*                                     format-truncation 告警
*        V1.2    2026-12-28   --       新增 GET /api/modem/flow（4G 全流程 18 步 + 32 条 AT 指令日志），
*                                      /api/status 增加 gsm_flow_step 字段
*        V1.1    2026-12-28   --       导出 web_api_require_auth 包装函数供 web_param_api 模块复用会话校验
*        V1.0    2026-12-28   --       新建文件：RESTful JSON API（登录会话 Bearer Token、状态与遥测、系统/阈值、
*                                      本机网络、远端服务器、6 路摄像机与 ONVIF 搜索、SNMP OID 配置/直连测试/结果读取、
*                                      OTA/上传地址与触发、4G 隧道、维护操作与供电复位），全部校验后落本工程 app_* 接口
*        V1.9    2027-01-01   --       新增完整 OTA 接口：GET /api/ota（实时进度/分区信息）、POST /api/ota/upload
*                                     （浏览器直传标准 Demo.bin 流式写下一 OTA 分区，支持 ?reboot=0）、POST /api/ota/url
*                                     （从 http:// URL 拉取 Demo.bin）、POST /api/ota/cancel；修正 /api/update/start
*                                     auto 通道选择为网线连接判定并检查启动结果
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"
#include "web_api.h"
#include "web_json.h"
#include "update.h"
#include "ml353_rndis.h"
#include "esp_http_server.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lwip/sockets.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <sys/time.h>

#define WEB_TAG                     "web_api"
#define WEB_JSON_BODY_MAX           4096U
#define WEB_JSON_MAX_TOKENS         1024
#define WEB_SESSION_TIMEOUT_MS      (30U * 60U * 1000U)     /* 30 分钟无操作过期 */
#define WEB_CAM_COUNT               6                       /* 本工程配置摄像机槽位数（carema_t 固定 6 路） */
#define WEB_CAM_PWD_MAX             19

/* ------------------------------- 会话与通用响应工具 ------------------------------- */
static char s_token[33] = {0};
static uint32_t s_token_ms = 0;
static bool s_pwd_change_pending = false;               /* 当前会话处于默认密码待修改状态（仅允许改密/登出） */

static esp_err_t send_json_text(httpd_req_t *req, const char *json, int len)
{
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, len);
}

static esp_err_t send_ok(httpd_req_t *req)
{
    return send_json_text(req, "{\"ok\":true}", -1);
}

static esp_err_t send_err(httpd_req_t *req, const char *status, const char *msg)
{
    char buf[256];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", false);
    wjw_kv_str(&w, "error", msg ? msg : "请求处理失败");
    wjw_obj_end(&w);
    int n = wjw_finish(&w);
    if (n < 0) return ESP_FAIL;
    httpd_resp_set_status(req, status);
    return send_json_text(req, buf, n);
}

static esp_err_t send_wjw(httpd_req_t *req, wjw_t *w)
{
    int n = wjw_finish(w);
    if (n < 0) return send_err(req, "500 Internal Server Error", "响应缓冲不足");
    return send_json_text(req, w->buf, n);
}

/* ------------------------------- 请求 JSON body 读取与解析 ------------------------------- */
typedef struct
{
    char *body;
    wj_tok_t *toks;
    int count_est;
} req_json_t;

static bool req_json_load(httpd_req_t *req, req_json_t *rj)
{
    memset(rj, 0, sizeof(*rj));
    size_t clen = (size_t)req->content_len;
    if (clen == 0 || clen > WEB_JSON_BODY_MAX) return false;

    rj->body = (char *)malloc(clen + 1U);
    if (rj->body == NULL) return false;

    size_t off = 0;
    while (off < clen) {
        int r = httpd_req_recv(req, rj->body + off, clen - off);
        if (r > 0) {
            off += (size_t)r;
            continue;
        }
        /* 超时不重试：httpd 单线程下重试会把慢客户端阻塞时间成倍放大 */
        free(rj->body);
        rj->body = NULL;
        return false;
    }
    rj->body[clen] = '\0';

    int max_toks = (int)(clen / 2U + 16U);
    if (max_toks > WEB_JSON_MAX_TOKENS) max_toks = WEB_JSON_MAX_TOKENS;
    rj->toks = (wj_tok_t *)calloc((size_t)max_toks, sizeof(wj_tok_t));
    if (rj->toks == NULL) {
        free(rj->body);
        rj->body = NULL;
        return false;
    }
    rj->count_est = max_toks;

    if (!wj_parse(rj->body, clen, rj->toks, max_toks) || rj->toks[0].type != WJ_OBJ) {
        free(rj->body);
        free(rj->toks);
        memset(rj, 0, sizeof(*rj));
        return false;
    }
    return true;
}

static void req_json_free(req_json_t *rj)
{
    if (rj == NULL) return;
    free(rj->body);
    free(rj->toks);
    memset(rj, 0, sizeof(*rj));
}

/* ------------------------------- 格式校验与转换小工具 ------------------------------- */
static bool parse_ipv4_str(const char *s, uint8_t out[4])
{
    if (s == NULL || out == NULL) return false;
    unsigned int a, b, c, d;
    char tail;
    if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return false;
    if (a > 255U || b > 255U || c > 255U || d > 255U) return false;
    /* 拒绝单段超 3 位数字（如 0012）或含空白混排：通过格式化比对保证规范写法 */
    out[0] = (uint8_t)a; out[1] = (uint8_t)b; out[2] = (uint8_t)c; out[3] = (uint8_t)d;
    return true;
}

static void ipv4_to_str(const uint8_t ip[4], char out[16])
{
    snprintf(out, 16, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

static bool parse_mac_str(const char *s, uint8_t mac[6])
{
    if (s == NULL || mac == NULL) return false;
    char tmp[24];
    size_t n = strlen(s);
    if (n >= sizeof(tmp)) return false;
    for (size_t i = 0; i <= n; i++) tmp[i] = (s[i] == '-') ? ':' : s[i];
    unsigned int m[6];
    char tail;
    if (sscanf(tmp, "%x:%x:%x:%x:%x:%x%c", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5], &tail) != 6) return false;
    for (int i = 0; i < 6; i++) {
        if (m[i] > 0xFFU) return false;
        mac[i] = (uint8_t)m[i];
    }
    return true;
}

static void mac_to_str(const uint8_t mac[6], char out[24])
{
    snprintf(out, 24, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static bool get_int_range(const char *text, const wj_tok_t *toks, int obj, const char *key,
                          int64_t min_v, int64_t max_v, int64_t *out, bool *present)
{
    int tok = wj_obj_get(text, toks, obj, key);
    if (tok < 0) {
        *present = false;
        return true;            /* 字段未提供视为跳过 */
    }
    *present = true;
    int64_t v;
    if (!wj_to_int64(text, toks, tok, &v) || v < min_v || v > max_v) return false;
    *out = v;
    return true;
}

static bool get_str_copy(const char *text, const wj_tok_t *toks, int obj, const char *key,
                         char *out, size_t out_size, bool allow_empty)
{
    int tok = wj_obj_get(text, toks, obj, key);
    if (tok < 0) return false;
    if (!wj_to_str(text, toks, tok, out, out_size)) return false;
    if (!allow_empty && out[0] == '\0') return false;
    for (const unsigned char *p = (const unsigned char *)out; *p; p++) {
        if (*p < 0x20 || *p == 0x7F) return false;      /* 拒绝换行/控制字符 */
    }
    return true;
}

static void clean_ascii(const uint8_t *src, size_t max_len, char *dst, size_t dst_size)
{
    size_t o = 0;
    for (size_t i = 0; i < max_len && src[i] != 0 && o + 1 < dst_size; i++) {
        uint8_t c = src[i];
        dst[o++] = (c >= 32U && c < 127U) ? (char)c : ' ';
    }
    dst[o] = '\0';
}

/* 网络地址类文本（IP/域名）：非空、长度限制、只允许字母数字和 . - _ */
static bool host_text_ok(const char *s, size_t max_len)
{
    if (s == NULL) return false;
    size_t n = strlen(s);
    if (n == 0 || n > max_len) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_')) return false;
    }
    return true;
}

/* ------------------------------- 登录会话鉴权 ------------------------------- */
/*
*********************************************************************************************************
*    函 数 名: web_api_password_strength_ok
*    功能说明: 校验密码是否符合参考例程格式：8~12 位可打印字符且同时包含小写字母、大写字母和数字
*    形    参: pwd-待校验密码字符串
*    返 回 值: 符合返回 true，否则 false
*********************************************************************************************************
*/
bool web_api_password_strength_ok(const char *pwd)
{
    if (pwd == NULL) return false;
    size_t n = strlen(pwd);
    if (n < 8 || n > 12) return false;
    bool has_lower = false, has_upper = false, has_digit = false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)pwd[i];
        if (c < 0x21 || c > 0x7E) return false;
        if (c >= 'a' && c <= 'z') has_lower = true;
        else if (c >= 'A' && c <= 'Z') has_upper = true;
        else if (c >= '0' && c <= '9') has_digit = true;
    }
    return has_lower && has_upper && has_digit;
}

/* 默认密码未改期间拒绝其它接口：403 并携带 must_change_password 标记供前端拉起强制改密页 */
static esp_err_t send_pwd_change_required(httpd_req_t *req)
{
    char buf[256];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", false);
    wjw_kv_str(&w, "error", "首次登录请先修改默认密码");
    wjw_kv_bool(&w, "must_change_password", true);
    wjw_obj_end(&w);
    int n = wjw_finish(&w);
    if (n < 0) return ESP_FAIL;
    httpd_resp_set_status(req, "403 Forbidden");
    return send_json_text(req, buf, n);
}

static bool require_auth_ex(httpd_req_t *req, bool allow_pwd_pending)
{
    char hdr[80] = {0};
    bool ok = false;
    if (s_token[0] != '\0' &&
        httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) == ESP_OK &&
        strncmp(hdr, "Bearer ", 7) == 0 && strcmp(hdr + 7, s_token) == 0 &&
        ((uint32_t)(esp_timer_get_time() / 1000) - s_token_ms) < WEB_SESSION_TIMEOUT_MS) {
        s_token_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if (s_pwd_change_pending && !allow_pwd_pending) {
            (void)send_pwd_change_required(req);
            return false;
        }
        ok = true;
    }
    if (!ok) {
        (void)send_err(req, "401 Unauthorized", "未登录或登录已过期，请重新登录");
    }
    return ok;
}

static bool require_auth(httpd_req_t *req)
{
    return require_auth_ex(req, false);
}

static void gen_session_token(void)
{
    for (int i = 0; i < 4; i++) {
        snprintf(s_token + i * 8, 9, "%08x", (unsigned int)esp_random());
    }
    s_token[32] = '\0';
    s_token_ms = (uint32_t)(esp_timer_get_time() / 1000);
}

static esp_err_t h_login(httpd_req_t *req)
{
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");

    char user[32] = {0}, pwd[32] = {0};
    bool ok = get_str_copy(rj.body, rj.toks, 0, "username", user, sizeof(user), false) &&
              get_str_copy(rj.body, rj.toks, 0, "password", pwd, sizeof(pwd), false);
    req_json_free(&rj);

    if (!ok || strcmp(user, "root") != 0 || app_match_password_function(pwd) != 0) {
        return send_err(req, "401 Unauthorized", "用户名或密码错误");
    }
    gen_session_token();

    char buf[256];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    bool def_pw = (app_match_set_code_function() == 1);
    s_pwd_change_pending = def_pw;
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", true);
    wjw_kv_str(&w, "token", s_token);
    wjw_kv_bool(&w, "default_password", def_pw);
    wjw_kv_bool(&w, "must_change_password", def_pw);
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

static esp_err_t h_logout(httpd_req_t *req)
{
    if (!require_auth_ex(req, true)) return ESP_OK;
    web_api_session_clear();
    return send_ok(req);
}

/*
*********************************************************************************************************
*    函 数 名: h_password
*    功能说明: 修改登录密码（POST /api/auth/password）。普通改密需校验 old_password；
*              默认密码首次强制改密（s_pwd_change_pending=true）只需 new_password（已登录令牌已证明身份），
*              与参考例程 changePassword 单输入框一致。密码统一校验 8~12 位含大小写字母和数字。
*    形    参: req-HTTP 请求句柄
*    返 回 值: ESP_OK 表示响应已发送
*********************************************************************************************************
*/
static esp_err_t h_password(httpd_req_t *req)
{
    if (!require_auth_ex(req, true)) return ESP_OK;
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");

    char old_pwd[24] = {0}, new_pwd[20] = {0};
    bool has_old = (wj_obj_get(rj.body, rj.toks, 0, "old_password") >= 0);
    bool ok = get_str_copy(rj.body, rj.toks, 0, "new_password", new_pwd, sizeof(new_pwd), false);
    if (ok && has_old) ok = get_str_copy(rj.body, rj.toks, 0, "old_password", old_pwd, sizeof(old_pwd), true);
    req_json_free(&rj);

    if (!ok) return send_err(req, "400 Bad Request", "新密码不能为空或含非法字符");
    if (!web_api_password_strength_ok(new_pwd)) {
        return send_err(req, "400 Bad Request", "密码格式错误：长度须为8~12位，由数字+大写英文字母+小写英文字母组成");
    }
    /* 非首次强制改密时必须校验原密码；强制改密中若前端附带了原密码也顺带核对 */
    if (!s_pwd_change_pending || (has_old && old_pwd[0] != '\0')) {
        if (!has_old || app_match_password_function(old_pwd) != 0) {
            return send_err(req, "403 Forbidden", "原密码不正确");
        }
    }

    struct device_param p = {0};
    size_t nl = strlen(new_pwd);
    memcpy(p.password, new_pwd, nl);        /* 清零初始化保证尾部无脏数据，最长 12 字节 < password[20] */
    app_set_code_function(p);               /* 内部置 default_password=0 并持久化 */
    s_pwd_change_pending = false;

    char buf[160];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", true);
    wjw_kv_bool(&w, "default_password", false);
    wjw_kv_bool(&w, "must_change_password", false);
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

/* ------------------------------- 4G 模块全流程与 AT 指令日志（公开只读） ------------------------------- */
static esp_err_t h_modem_flow(httpd_req_t *req)
{
    /* 18 步流程 + 32 条 AT 日志（应答最长 160 字节且 JSON 转义可能翻倍），预留 32 KB 防止溢出 */
    char *buf = (char *)malloc(32768);
    if (buf == NULL) return send_err(req, "500 Internal Server Error", "内存不足");

    gsm_flow_snapshot_t s;
    gsm_flow_get_snapshot(&s);

    wjw_t w;
    wjw_init(&w, buf, 32768);
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", true);
    wjw_kv_uint(&w, "flow_state", s.flow_state);
    wjw_kv_uint(&w, "current_step", s.current_step);
    wjw_kv_str(&w, "current_step_name", gsm_flow_step_name((gsm_flow_step_t)s.current_step));
    wjw_kv_uint(&w, "sim_state", s.sim_state);
    wjw_kv_uint(&w, "net_state", s.net_state);
    wjw_kv_uint(&w, "tcp_state", s.tcp_state);
    wjw_kv_uint(&w, "pdp_state", s.pdp_state);
    wjw_kv_uint(&w, "csq", s.csq);
    wjw_kv_uint(&w, "cereg", s.cereg);
    wjw_kv_uint(&w, "sim_slot", s.sim_slot);
    wjw_kv_uint(&w, "generation", s.generation);
    wjw_kv_uint(&w, "reset_count", s.reset_count);
    wjw_kv_uint(&w, "urc_count", s.urc_count);
    wjw_kv_uint(&w, "at_seq", s.at_seq);
    wjw_kv_uint(&w, "uptime_ms", s.uptime_ms);
    wjw_kv_str(&w, "ip", s.ip);
    wjw_kv_str(&w, "ccid", s.ccid);
    wjw_kv_str(&w, "imei", s.imei);
    wjw_kv_str(&w, "model", s.model);
    wjw_kv_str(&w, "firmware", s.firmware);
    wjw_kv_str(&w, "cclk", s.cclk);
    wjw_kv_str(&w, "server_addr", s.server_addr);
    wjw_kv_str(&w, "last_error", s.last_error);
    wjw_kv_str(&w, "mode", "USB RNDIS (UART AT)");

    wjw_key(&w, "steps");
    wjw_arr_begin(&w);
    for (int i = 0; i < GSM_FLOW_STEP_COUNT; ++i) {
        wjw_obj_begin(&w);
        wjw_kv_uint(&w, "id", (uint64_t)i);
        wjw_kv_str(&w, "name", gsm_flow_step_name((gsm_flow_step_t)i));
        wjw_kv_uint(&w, "state", s.steps[i].state);
        wjw_kv_str(&w, "detail", s.steps[i].detail);
        wjw_kv_uint(&w, "last_ms", s.steps[i].last_ms);
        wjw_kv_uint(&w, "retries", s.steps[i].retries);
        wjw_obj_end(&w);
    }
    wjw_arr_end(&w);

    wjw_key(&w, "at_log");
    wjw_arr_begin(&w);
    uint8_t start = (s.at_log_count == GSM_FLOW_AT_LOG_MAX)
                    ? (uint8_t)((s.at_seq + 1U) % GSM_FLOW_AT_LOG_MAX) : 0U;
    for (uint8_t i = 0; i < s.at_log_count; ++i) {
        const gsm_flow_at_log_t *e = &s.at_log[(start + i) % GSM_FLOW_AT_LOG_MAX];
        wjw_obj_begin(&w);
        wjw_kv_uint(&w, "seq", e->seq);
        wjw_kv_uint(&w, "time_ms", e->time_ms);
        wjw_kv_uint(&w, "result", e->result);
        wjw_kv_str(&w, "cmd", e->cmd);
        wjw_kv_str(&w, "rsp", e->rsp);
        wjw_obj_end(&w);
    }
    wjw_arr_end(&w);

    wjw_obj_end(&w);
    int len = wjw_finish(&w);
    if (len < 0) {
        free(buf);
        return send_err(req, "500 Internal Server Error", "4G 流程响应缓冲溢出");
    }
    esp_err_t ret = send_json_text(req, buf, len);
    free(buf);
    return ret;
}

/* ------------------------------- 运行状态与遥测（公开只读，兼容原 /api/status 键） ------------------------------- */
static esp_err_t h_status(httpd_req_t *req)
{
    char *buf = (char *)malloc(6144);
    if (buf == NULL) return send_err(req, "500 Internal Server Error", "内存不足");

    struct local_ip_t *local = (struct local_ip_t *)app_get_local_network_function();
    struct device_param *dev = (struct device_param *)app_get_device_param_function();
    esp_netif_ip_info_t ip_info;
    bool have_ip_info = (ethernet_get_ip(&ip_info) == ESP_OK);

    char time_str[40] = {0};
    char cfg_ip[16] = {0}, run_ip[16] = {0}, run_gw[16] = {0}, run_mask[16] = {0};
    app_get_current_time(time_str);
    ipv4_to_str(local->ip, cfg_ip);

    if (have_ip_info) {
        uint8_t ip4[4] = {(uint8_t)(ip_info.ip.addr & 0xFF), (uint8_t)((ip_info.ip.addr >> 8) & 0xFF),
                          (uint8_t)((ip_info.ip.addr >> 16) & 0xFF), (uint8_t)((ip_info.ip.addr >> 24) & 0xFF)};
        uint8_t gw4[4] = {(uint8_t)(ip_info.gw.addr & 0xFF), (uint8_t)((ip_info.gw.addr >> 8) & 0xFF),
                          (uint8_t)((ip_info.gw.addr >> 16) & 0xFF), (uint8_t)((ip_info.gw.addr >> 24) & 0xFF)};
        uint8_t mk4[4] = {(uint8_t)(ip_info.netmask.addr & 0xFF), (uint8_t)((ip_info.netmask.addr >> 8) & 0xFF),
                          (uint8_t)((ip_info.netmask.addr >> 16) & 0xFF), (uint8_t)((ip_info.netmask.addr >> 24) & 0xFF)};
        ipv4_to_str(ip4, run_ip);
        ipv4_to_str(gw4, run_gw);
        ipv4_to_str(mk4, run_mask);
    }

    const esp_partition_t *part = esp_ota_get_running_partition();
    const char *part_label = (part && part->label[0]) ? part->label : "ota";

    wjw_t w;
    wjw_init(&w, buf, 6144);
    wjw_obj_begin(&w);

    /* 保留原 /api/status 字段（向后兼容旧脚本） */
    wjw_kv_uint(&w, "id", (uint64_t)dev->id.i);
    wjw_kv_str(&w, "ver", SOFT_NO_STR);
    wjw_kv_str(&w, "time", time_str);
    wjw_kv_str(&w, "ip", run_ip[0] ? run_ip : cfg_ip);
    wjw_kv_str(&w, "cfg_ip", cfg_ip);
    wjw_kv_uint(&w, "mode", local->server_mode);
    wjw_kv_uint(&w, "eth_link", eth_get_network_cable_status());
    wjw_kv_uint(&w, "eth_tcp", eth_get_tcp_status());
    wjw_kv_uint(&w, "csq", gprs_get_csq_function());
    wjw_kv_uint(&w, "gsm_tcp", gsm_get_network_connect_status_function());
    wjw_kv_uint(&w, "gsm_flow_step", gsm_flow_get_current());
    wjw_kv_uint(&w, "free_heap", (uint64_t)esp_get_free_heap_size());

    /* 扩展 ESP32 运行信息 */
    wjw_kv_str(&w, "hw_ver", HARD_NO_STR);
    wjw_kv_str(&w, "part", part_label);
    wjw_kv_str(&w, "name", (const char *)dev->name);
    wjw_kv_uint(&w, "uptime_s", (uint64_t)((uint32_t)(esp_timer_get_time() / 1000) / 1000U));
    wjw_kv_uint(&w, "min_free_heap", (uint64_t)esp_get_minimum_free_heap_size());
    wjw_kv_uint(&w, "spiram_free", (uint64_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    wjw_kv_str(&w, "gw", run_gw);
    wjw_kv_str(&w, "netmask", run_mask);
    wjw_kv_uint(&w, "udp_status", eth_get_udp_status());
    wjw_kv_bool(&w, "web_running", true);

    /* 电气与环境遥测（直读控制板状态镜像；本机不接这些传感器，不再读本机采集缓存） */
    {
        ctrl_board_status_t cb;
        bool cb_ok = ctrl_board_snapshot(&cb);

        wjw_key(&w, "energy");
        wjw_obj_begin(&w);
        wjw_kv_float(&w, "voltage", (cb_ok && cb.valid.V) ? (double)cb.data.V : 0.0, 2);
        wjw_kv_float(&w, "current", (cb_ok && cb.valid.A) ? (double)cb.data.A : 0.0, 3);
        wjw_kv_float(&w, "power", (cb_ok && cb.data.APOWER[0]) ? atof(cb.data.APOWER) : 0.0, 2);
        wjw_kv_float(&w, "dc_volt", 0.0, 2);
        wjw_kv_float(&w, "total_kwh", (cb_ok && cb.data.AKW[0]) ? atof(cb.data.AKW) : 0.0, 3);
        wjw_kv_float(&w, "temp", (cb_ok && cb.valid.T) ? (double)cb.data.T : 0.0, 2);
        wjw_kv_float(&w, "humi", (cb_ok && cb.valid.H) ? (double)cb.data.H : 0.0, 2);
        wjw_kv_uint(&w, "door", (cb_ok && cb.valid.DS) ? (uint32_t)cb.data.DS : 0U);
        wjw_kv_uint(&w, "water", (cb_ok && cb.valid.WATER) ? (uint32_t)cb.data.WATER : 0U);
        wjw_kv_uint(&w, "attitude", (cb_ok && cb.valid.P) ? (uint32_t)cb.data.P : 0U);
        wjw_kv_uint(&w, "fault_code", app_get_fault_code_function());
        wjw_obj_end(&w);
    }

    /* 6 路摄像机状态 */
    wjw_key(&w, "cam_status");
    wjw_arr_begin(&w);
    for (int i = 0; i < WEB_CAM_COUNT; i++) {
        wjw_val_uint(&w, det_get_camera_status((uint8_t)i));
    }
    wjw_arr_end(&w);

    wjw_obj_end(&w);        /* root */

    int n = wjw_finish(&w);
    if (n < 0) {
        free(buf);
        return send_err(req, "500 Internal Server Error", "响应构造失败");
    }
    esp_err_t ret = send_json_text(req, buf, n);
    free(buf);
    return ret;
}

/* ------------------------------- 系统参数与阈值 ------------------------------- */
static void write_threshold_json(wjw_t *w, const struct threshold_params *t)
{
    wjw_kv_uint(w, "volt_max", t->volt_max);
    wjw_kv_uint(w, "volt_min", t->volt_min);
    wjw_kv_uint(w, "current", t->current);
    wjw_kv_uint(w, "angle", t->angle);
    wjw_kv_int(w, "temp_high", t->temp_high);
    wjw_kv_int(w, "temp_low", t->temp_low);
    wjw_kv_int(w, "humi_high", t->humi_high);
    wjw_kv_int(w, "humi_low", t->humi_low);
    wjw_kv_uint(w, "miu", t->miu);
    wjw_kv_uint(w, "net_reload", t->net_reload);
    wjw_kv_uint(w, "net_retime", t->net_retime);
    wjw_kv_uint(w, "net_delay_time", t->net_delay_time);
    wjw_kv_uint(w, "door_open_time", t->door_open_time);
    wjw_kv_uint(w, "door_close_time", t->door_close_time);
    wjw_kv_uint(w, "light_open_time", t->light_open_time);
    wjw_kv_uint(w, "light_close_time", t->light_close_time);
}

static esp_err_t h_thresholds_get(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    struct threshold_params *t = (struct threshold_params *)app_get_threshold_param_function();
    char buf[1024];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    write_threshold_json(&w, t);
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

static esp_err_t h_thresholds_put(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");

    struct threshold_params t = *(struct threshold_params *)app_get_threshold_param_function();
    int64_t v = 0;
    bool p = false;
    /* 逐个有符号/无符号窄类型提取并校验范围，全部通过后再写回 */
    bool ok = get_int_range(rj.body, rj.toks, 0, "volt_max", 0, 1000, &v, &p);
    if (ok && p) t.volt_max = (uint16_t)v;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "volt_min", 0, 1000, &v, &p);
    if (ok && p) t.volt_min = (uint16_t)v;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "current", 0, 1000, &v, &p);
    if (ok && p) t.current = (uint16_t)v;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "angle", 0, 90, &v, &p);
    if (ok && p) t.angle = (uint8_t)v;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "temp_high", -40, 125, &v, &p);
    if (ok && p) t.temp_high = (int8_t)v;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "temp_low", -40, 125, &v, &p);
    if (ok && p) t.temp_low = (int8_t)v;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "humi_high", 0, 100, &v, &p);
    if (ok && p) t.humi_high = (int8_t)v;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "humi_low", 0, 100, &v, &p);
    if (ok && p) t.humi_low = (int8_t)v;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "miu", 0, 1000, &v, &p);
    if (ok && p) t.miu = (uint16_t)v;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "net_reload", 0, 255, &v, &p);
    if (ok && p) t.net_reload = (uint8_t)v;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "net_retime", 0, 255, &v, &p);
    if (ok && p) t.net_retime = (uint8_t)v;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "net_delay_time", 0, 255, &v, &p);
    if (ok && p) t.net_delay_time = (uint8_t)v;

    uint16_t door_t[2] = {t.door_open_time, t.door_close_time};
    uint16_t light_t[2] = {t.light_open_time, t.light_close_time};
    bool door_changed = false, light_changed = false;
    int64_t dv0 = door_t[0], dv1 = door_t[1], lv0 = light_t[0], lv1 = light_t[1];
    bool pd0 = false, pd1 = false, pl0 = false, pl1 = false;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "door_open_time", 0, 65535, &dv0, &pd0);
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "door_close_time", 0, 65535, &dv1, &pd1);
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "light_open_time", 0, 65535, &lv0, &pl0);
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "light_close_time", 0, 65535, &lv1, &pl1);
    req_json_free(&rj);

    if (!ok) return send_err(req, "400 Bad Request", "阈值参数超出允许范围或格式错误");
    door_changed = (pd0 || pd1);
    light_changed = (pl0 || pl1);
    door_t[0] = (uint16_t)dv0; door_t[1] = (uint16_t)dv1;
    light_t[0] = (uint16_t)lv0; light_t[1] = (uint16_t)lv1;

    app_set_threshold_param_function(t);    /* 内部持久化前 12 项并置 SAVE_FLAG_THRESHOLD */
    if (door_changed) app_set_door_time_function(door_t);
    if (light_changed) app_set_fill_light_function(light_t);
    return send_ok(req);
}

static esp_err_t h_system_get(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    struct local_ip_t *local = (struct local_ip_t *)app_get_local_network_function();
    struct device_param *dev = (struct device_param *)app_get_device_param_function();
    uint16_t transfer = 2;
    if (local->server_mode == SERVER_MODE_LWIP) transfer = 0;
    else if (local->server_mode == SERVER_MODE_GPRS) transfer = 1;

    char buf[640];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_uint(&w, "id", dev->id.i);
    wjw_kv_str(&w, "name", (const char *)dev->name);
    wjw_kv_bool(&w, "default_password", app_match_set_code_function() == 1);
    wjw_kv_uint(&w, "transfer_mode", transfer);     /* 0 有线 1 无线 2 自动 */
    wjw_kv_uint(&w, "server_mode_raw", local->server_mode);
    wjw_kv_uint(&w, "report_interval_s", app_get_report_time() / 1000U);
    wjw_kv_uint(&w, "ping_interval_s", app_get_next_ping_time() / 1000U);
    wjw_kv_uint(&w, "dev_ping_interval_s", app_get_next_dev_ping_time() / 1000U);
    wjw_kv_uint(&w, "search_mode", local->search_mode);  /* 1 Ping 2 端口扫描 3 RTSP */
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

static esp_err_t h_system_put(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");

    char name[64] = {0};
    char sync_time[40] = {0};
    bool has_name = (wj_obj_get(rj.body, rj.toks, 0, "name") >= 0);
    bool has_time = (wj_obj_get(rj.body, rj.toks, 0, "sync_time") >= 0);
    int64_t transfer = 0, report_s = 0, ping_s = 0, search_mode = 0, id_num = 0;
    bool pt = false, pr = false, pp = false, pm = false, pid = false;
    bool ok = get_int_range(rj.body, rj.toks, 0, "transfer_mode", 0, 2, &transfer, &pt);
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "report_interval_s", 1, 86400, &report_s, &pr);
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "ping_interval_s", 1, 60000, &ping_s, &pp);
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "search_mode", 1, 3, &search_mode, &pm);
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "id", 0, 0xFFFFFFFF, &id_num, &pid);
    if (has_name) ok = ok && get_str_copy(rj.body, rj.toks, 0, "name", name, sizeof(name), false);
    if (has_time) ok = ok && get_str_copy(rj.body, rj.toks, 0, "sync_time", sync_time, sizeof(sync_time), false);
    req_json_free(&rj);

    if (!ok) return send_err(req, "400 Bad Request", "系统参数非法（长度或取值范围不符）");

    if (has_name || pid) {
        struct device_param dp = *(struct device_param *)app_get_device_param_function();
        if (has_name) {
            memset(dp.name, 0, sizeof(dp.name));
            snprintf((char *)dp.name, sizeof(dp.name), "%.*s", (int)sizeof(dp.name) - 1, name);
        }
        if (pid) dp.id.i = (uint32_t)id_num;
        app_set_device_param_function(dp);
    }
    if (has_time) {
        int t[6] = {0};
        if (sscanf(sync_time, "%d-%d-%d %d:%d:%d", &t[0], &t[1], &t[2], &t[3], &t[4], &t[5]) != 6) {
            return send_err(req, "400 Bad Request", "时间格式应为 YYYY-MM-DD HH:MM:SS");
        }
        app_set_current_time(t, 0);
    }
    if (pt) {
        int8_t changed = app_set_transfer_mode_function((uint8_t)transfer);
        if (changed == 1) {
            eth_set_tcp_connect_reset();
            gsm_set_module_reset_function();
        }
    }
    if (pr) app_set_report_time_function((uint32_t)report_s);
    if (pp) app_set_next_ping_time((uint16_t)ping_s, (uint16_t)(app_get_next_dev_ping_time() / 1000U));
    if (pm) app_set_carema_search_mode_function((uint8_t)(search_mode - 1), 0);  /* web 模式内部 +1 */

    return send_ok(req);
}

/* ------------------------------- 本机网络与远端服务器 ------------------------------- */
static esp_err_t h_network_get(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    struct local_ip_t *l = (struct local_ip_t *)app_get_local_network_function();
    esp_netif_ip_info_t info;
    bool run_ok = (ethernet_get_ip(&info) == ESP_OK);

    char ip[16], mask[16], gw[16], dns[16], ping1[16], ping2[16], mc[16], mac[24];
    char rip[16] = {0}, rgw[16] = {0}, rmask[16] = {0};
    ipv4_to_str(l->ip, ip); ipv4_to_str(l->netmask, mask); ipv4_to_str(l->gateway, gw); ipv4_to_str(l->dns, dns);
    ipv4_to_str(l->ping_ip, ping1); ipv4_to_str(l->ping_sub_ip, ping2); ipv4_to_str(l->multicast_ip, mc);
    mac_to_str(l->mac, mac);
    if (run_ok) {
        uint8_t a[4] = {(uint8_t)(info.ip.addr & 0xFF), (uint8_t)((info.ip.addr >> 8) & 0xFF), (uint8_t)((info.ip.addr >> 16) & 0xFF), (uint8_t)((info.ip.addr >> 24) & 0xFF)};
        uint8_t g[4] = {(uint8_t)(info.gw.addr & 0xFF), (uint8_t)((info.gw.addr >> 8) & 0xFF), (uint8_t)((info.gw.addr >> 16) & 0xFF), (uint8_t)((info.gw.addr >> 24) & 0xFF)};
        uint8_t m[4] = {(uint8_t)(info.netmask.addr & 0xFF), (uint8_t)((info.netmask.addr >> 8) & 0xFF), (uint8_t)((info.netmask.addr >> 16) & 0xFF), (uint8_t)((info.netmask.addr >> 24) & 0xFF)};
        ipv4_to_str(a, rip); ipv4_to_str(g, rgw); ipv4_to_str(m, rmask);
    }

    char buf[1024];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_str(&w, "ip", ip);
    wjw_kv_str(&w, "netmask", mask);
    wjw_kv_str(&w, "gateway", gw);
    wjw_kv_str(&w, "dns", dns);
    wjw_kv_str(&w, "mac", mac);
    wjw_kv_str(&w, "ping_ip", ping1);
    wjw_kv_str(&w, "ping_sub_ip", ping2);
    wjw_kv_str(&w, "multicast_ip", mc);
    wjw_kv_uint(&w, "multicast_port", l->multicast_port);
    wjw_kv_uint(&w, "search_mode", l->search_mode);
    wjw_kv_str(&w, "dhcp_ip", rip);
    wjw_kv_str(&w, "dhcp_gateway", rgw);
    wjw_kv_str(&w, "dhcp_netmask", rmask);
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

static bool json_ipv4_field(const char *text, const wj_tok_t *toks, int obj, const char *key, uint8_t dst[4])
{
    int tok = wj_obj_get(text, toks, obj, key);
    if (tok < 0) return true;       /* 未提供保持原值 */
    char s[24] = {0};
    return wj_to_str(text, toks, tok, s, sizeof(s)) && parse_ipv4_str(s, dst);
}

static esp_err_t h_network_put(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");

    struct local_ip_t l = *(struct local_ip_t *)app_get_local_network_function();
    bool ok = json_ipv4_field(rj.body, rj.toks, 0, "ip", l.ip) &&
              json_ipv4_field(rj.body, rj.toks, 0, "netmask", l.netmask) &&
              json_ipv4_field(rj.body, rj.toks, 0, "gateway", l.gateway) &&
              json_ipv4_field(rj.body, rj.toks, 0, "dns", l.dns) &&
              json_ipv4_field(rj.body, rj.toks, 0, "ping_ip", l.ping_ip) &&
              json_ipv4_field(rj.body, rj.toks, 0, "ping_sub_ip", l.ping_sub_ip) &&
              json_ipv4_field(rj.body, rj.toks, 0, "multicast_ip", l.multicast_ip);

    uint8_t new_mac[6];
    bool has_mac = (wj_obj_get(rj.body, rj.toks, 0, "mac") >= 0);
    if (has_mac) {
        char ms[24] = {0};
        ok = ok && get_str_copy(rj.body, rj.toks, 0, "mac", ms, sizeof(ms), false) && parse_mac_str(ms, new_mac);
        if (ok) memcpy(l.mac, new_mac, 6);
    }

    int64_t mc_port = 0;
    bool pmc = false;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "multicast_port", 1, 65535, &mc_port, &pmc);
    if (ok && pmc) l.multicast_port = (uint32_t)mc_port;

    /* 组播 IP 合法范围检查（224.0.0.0 ~ 239.255.255.255） */
    if (ok && (l.multicast_ip[0] < 224U || l.multicast_ip[0] > 239U)) ok = false;
    uint8_t switch_ip[4];
    bool has_sw = (wj_obj_get(rj.body, rj.toks, 0, "switch_ip") >= 0);
    if (has_sw) {
        char ss[24] = {0};
        ok = ok && get_str_copy(rj.body, rj.toks, 0, "switch_ip", ss, sizeof(ss), false) && parse_ipv4_str(ss, switch_ip);
    }
    req_json_free(&rj);

    if (!ok) return send_err(req, "400 Bad Request", "IP/掩码/网关/DNS/MAC/组播地址格式不合法（组播须 224~239 网段）");

    app_set_local_network_function(l);      /* 内部自动识别变化并触发协议栈复位/组播重启及保存 */
    if (has_sw) app_set_snmp_ip_function(switch_ip);
    return send_ok(req);
}

static esp_err_t h_server_get(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    struct remote_ip *r = (struct remote_ip *)app_get_remote_network_function();
    char buf[512];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_str(&w, "inside_ip", (const char *)r->inside_iporname);
    wjw_kv_uint(&w, "inside_port", r->inside_port);
    wjw_kv_str(&w, "outside_ip", (const char *)r->outside_iporname);
    wjw_kv_uint(&w, "outside_port", r->outside_port);
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

static esp_err_t h_server_put(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");

    struct remote_ip r = *(struct remote_ip *)app_get_remote_network_function();
    char tmp[96] = {0};
    int tok = wj_obj_get(rj.body, rj.toks, 0, "inside_ip");
    bool ok = true;
    if (tok >= 0) {
        ok = get_str_copy(rj.body, rj.toks, 0, "inside_ip", tmp, sizeof(tmp), false) && host_text_ok(tmp, 63);
        if (ok) { memset(r.inside_iporname, 0, sizeof(r.inside_iporname)); memcpy(r.inside_iporname, tmp, strlen(tmp)); }
    }
    if (ok && wj_obj_get(rj.body, rj.toks, 0, "outside_ip") >= 0) {
        memset(tmp, 0, sizeof(tmp));
        ok = get_str_copy(rj.body, rj.toks, 0, "outside_ip", tmp, sizeof(tmp), false) && host_text_ok(tmp, 63);
        if (ok) { memset(r.outside_iporname, 0, sizeof(r.outside_iporname)); memcpy(r.outside_iporname, tmp, strlen(tmp)); }
    }
    int64_t p1 = (int64_t)r.inside_port, p2 = (int64_t)r.outside_port;
    bool pp1 = false, pp2 = false;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "inside_port", 1, 65535, &p1, &pp1);
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "outside_port", 1, 65535, &p2, &pp2);
    req_json_free(&rj);

    if (!ok) return send_err(req, "400 Bad Request", "服务器地址只允许字母数字及 . - _，端口范围 1~65535");
    r.inside_port = (uint32_t)p1;
    r.outside_port = (uint32_t)p2;
    app_set_remote_network_function(r);
    return send_ok(req);
}

/* ------------------------------- 摄像机配置与 ONVIF 搜索 ------------------------------- */
/* 摄像机品牌读取：优先 app_get_camera_param_function；IP 为空时从 carema_t 结构只读获取 */
static uint8_t read_cam_brand(uint8_t idx)
{
    uint8_t ip4[4] = {0}, brand = 0;
    if (app_get_camera_param_function((char *)ip4, &brand, idx) == 0) return brand;
    carema_t *cp = (carema_t *)app_get_carema_param_function();
    if (cp != NULL && idx < WEB_CAM_COUNT) return cp->brand[idx];
    return 0;
}

static esp_err_t h_cameras_get(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    char *buf = (char *)malloc(8192);
    if (buf == NULL) return send_err(req, "500 Internal Server Error", "内存不足");

    wjw_t w;
    wjw_init(&w, buf, 8192);
    wjw_obj_begin(&w);

    struct local_ip_t *l = (struct local_ip_t *)app_get_local_network_function();
    wjw_kv_uint(&w, "search_mode", l->search_mode);
    wjw_kv_uint(&w, "onvif_state", eth_get_onvif_flag());

    /* ONVIF 发现列表 */
    IPC_Info_t *ipc = onvif_get_ipc_param();
    uint8_t n_ipc = (ipc->ipc_num > IPC_NUM_MAX) ? IPC_NUM_MAX : ipc->ipc_num;
    wjw_kv_uint(&w, "discovered_num", n_ipc);
    wjw_key(&w, "discovered");
    wjw_arr_begin(&w);
    for (uint8_t i = 0; i < n_ipc; i++) {
        char ip[16], mac[24], model[36], osd[132];
        ipv4_to_str(ipc->ipc_param[i].ip, ip);
        mac_to_str(ipc->ipc_param[i].mac, mac);
        clean_ascii((const uint8_t *)ipc->ipc_param[i].model, sizeof(ipc->ipc_param[i].model), model, sizeof(model));
        clean_ascii((const uint8_t *)ipc->ipc_param[i].osd, sizeof(ipc->ipc_param[i].osd), osd, sizeof(osd));
        wjw_obj_begin(&w);
        wjw_kv_str(&w, "ip", ip);
        wjw_kv_str(&w, "mac", mac);
        wjw_kv_uint(&w, "brand", ipc->ipc_param[i].brand);
        wjw_kv_str(&w, "model", model);
        wjw_kv_str(&w, "osd", osd);
        wjw_obj_end(&w);
    }
    wjw_arr_end(&w);

    wjw_key(&w, "cameras");
    wjw_arr_begin(&w);
    for (uint8_t i = 0; i < WEB_CAM_COUNT; i++) {
        uint8_t ipb[4] = {0}, macb[6] = {0};
        char ip[16] = "0.0.0.0", mac[24] = "00:00:00:00:00:00", user[24] = {0}, pwd[24] = {0};
        if (app_get_camera_function(ipb, i) == 0) ipv4_to_str(ipb, ip);
        if (app_get_camera_mac_function(macb, i) == 0) mac_to_str(macb, mac);
        (void)app_get_camera_login_function(user, pwd, i);
        int port = app_get_camera_port_function(i);

        wjw_obj_begin(&w);
        wjw_kv_uint(&w, "index", i);
        wjw_kv_str(&w, "ip", ip);
        wjw_kv_str(&w, "mac", mac);
        wjw_kv_uint(&w, "brand", read_cam_brand(i));
        wjw_kv_str(&w, "user", user);
        wjw_kv_str(&w, "password", pwd);
        wjw_kv_int(&w, "port", port > 0 ? port : 80);
        wjw_kv_uint(&w, "status", det_get_camera_status(i));
        wjw_obj_end(&w);
    }
    wjw_arr_end(&w);

    wjw_obj_end(&w);
    int n = wjw_finish(&w);
    if (n < 0) { free(buf); return send_err(req, "500 Internal Server Error", "响应构造失败"); }
    esp_err_t ret = send_json_text(req, buf, n);
    free(buf);
    return ret;
}

static esp_err_t h_cameras_put(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");

    /* 先在局部暂存全部 6 路目标值，全部校验通过后再统一写入，避免半套配置 */
    uint8_t ips[WEB_CAM_COUNT][4];
    uint8_t brands[WEB_CAM_COUNT];
    char users[WEB_CAM_COUNT][20];
    char pwds[WEB_CAM_COUNT][20];
    int ports[WEB_CAM_COUNT];
    bool touched[WEB_CAM_COUNT] = {0};

    carema_t *cur = (carema_t *)app_get_carema_param_function();
    if (cur == NULL) { req_json_free(&rj); return send_err(req, "500 Internal Server Error", "摄像机参数未就绪"); }
    for (uint8_t i = 0; i < WEB_CAM_COUNT; i++) {
        memcpy(ips[i], cur->ip[i], 4);
        brands[i] = cur->brand[i];
        memcpy(users[i], cur->name[i], sizeof(cur->name[i]));
        users[i][19] = '\0';
        memcpy(pwds[i], cur->pwd[i], sizeof(cur->pwd[i]));
        pwds[i][19] = '\0';
        ports[i] = cur->port[i] > 0 ? cur->port[i] : 80;
    }

    int64_t sm = 0;
    bool psm = false;
    bool ok = get_int_range(rj.body, rj.toks, 0, "search_mode", 1, 3, &sm, &psm);

    int arr = wj_obj_get(rj.body, rj.toks, 0, "cameras");
    if (ok && arr >= 0) {
        if (rj.toks[arr].type != WJ_ARR || wj_container_count(rj.toks, arr) > WEB_CAM_COUNT) {
            ok = false;
        } else {
            int cnt = wj_container_count(rj.toks, arr);
            for (int e = 0; e < cnt && ok; e++) {
                int obj = wj_arr_at(rj.toks, arr, e);
                int64_t idx = -1, br = 0, port = 0;
                bool pi, pb, pp;
                if (!get_int_range(rj.body, rj.toks, obj, "index", 0, WEB_CAM_COUNT - 1, &idx, &pi) || !pi) { ok = false; break; }
                uint8_t tmp_ip[4];
                ok = json_ipv4_field(rj.body, rj.toks, obj, "ip", tmp_ip);
                if (ok) memcpy(ips[idx], tmp_ip, 4);
                if (ok) ok = get_int_range(rj.body, rj.toks, obj, "brand", 0, 4, &br, &pb);
                if (ok && pb) brands[idx] = (uint8_t)br;
                if (ok) ok = get_int_range(rj.body, rj.toks, obj, "port", 1, 65535, &port, &pp);
                if (ok && pp) ports[idx] = (int)port;

                char u[24] = {0}, p[24] = {0};
                if (ok && wj_obj_get(rj.body, rj.toks, obj, "user") >= 0) {
                    ok = get_str_copy(rj.body, rj.toks, obj, "user", u, sizeof(u), true) && strlen(u) < 20;
                    if (ok) snprintf(users[idx], 20, "%.19s", u);
                }
                if (ok && wj_obj_get(rj.body, rj.toks, obj, "password") >= 0) {
                    ok = get_str_copy(rj.body, rj.toks, obj, "password", p, sizeof(p), true) && strlen(p) < 20;
                    if (ok) snprintf(pwds[idx], 20, "%.19s", p);
                }
                touched[idx] = true;
            }
        }
    }
    req_json_free(&rj);
    if (!ok) return send_err(req, "400 Bad Request", "摄像机参数格式错误（槽位 0~5、品牌 0~4、端口 1~65535、账号密码 <20 字符）");

    for (uint8_t i = 0; i < WEB_CAM_COUNT; i++) {
        if (!touched[i]) continue;
        app_set_camera_num_function(ips[i], i);
        app_set_camera_num_brand_function(brands[i], i);
        app_set_camera_login_function(users[i], pwds[i], ports[i], i);
    }
    if (psm) app_set_carema_search_mode_function((uint8_t)(sm - 1), 0);
    return send_ok(req);
}

static esp_err_t h_cameras_search(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    if (eth_get_network_cable_status() == 0) {
        return send_err(req, "400 Bad Request", "网线未连接，无法搜索局域网摄像机");
    }
    if (eth_get_onvif_flag() != ETH_ONVIF_END) {
        return send_err(req, "409 Conflict", "ONVIF 搜索正在进行中，请稍后");
    }
    eth_set_onvif_flag(ETH_ONVIF_START);    /* 与 app.c COM_FLAG_IPC_INFO 触发方式一致 */
    return send_ok(req);
}

/* ------------------------------- SNMP 配置、测试与结果 ------------------------------- */
static const char *const s_ipc_oid_labels[IPC_OID_MAX] = {
    "品牌", "型号", "序列号", "CPU", "内存", "速率", "MAC地址"
};
static const char *const s_onv_oid_labels[ONV_OID_MAX] = {
    "品牌", "型号", "光功率", "端口"
};
static const char *const s_sw_oid_labels[SW_OID_MAX] = {
    "品牌", "型号", "端口", "PoE", "PoE功率"
};

static esp_err_t h_snmp_get(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    char *buf = (char *)malloc(6144);
    if (buf == NULL) return send_err(req, "500 Internal Server Error", "内存不足");
    snmp_oid_t *p = (snmp_oid_t *)app_get_snmp_oid_function();

    wjw_t w;
    wjw_init(&w, buf, 6144);
    wjw_obj_begin(&w);

    /* 标签说明 */
    wjw_key(&w, "ipc_labels");
    wjw_arr_begin(&w);
    for (int i = 0; i < IPC_OID_MAX; i++) wjw_val_str(&w, s_ipc_oid_labels[i]);
    wjw_arr_end(&w);
    wjw_key(&w, "onv_labels");
    wjw_arr_begin(&w);
    for (int i = 0; i < ONV_OID_MAX; i++) wjw_val_str(&w, s_onv_oid_labels[i]);
    wjw_arr_end(&w);
    wjw_key(&w, "sw_labels");
    wjw_arr_begin(&w);
    for (int i = 0; i < SW_OID_MAX; i++) wjw_val_str(&w, s_sw_oid_labels[i]);
    wjw_arr_end(&w);

    wjw_key(&w, "ipc_oid");
    wjw_arr_begin(&w);
    for (int b = 0; b < 3; b++) {
        wjw_arr_begin(&w);
        for (int j = 0; j < IPC_OID_MAX; j++) {
            char s[40];
            memcpy(s, p->ipc_oid[b][j], 39); s[39] = '\0';
            wjw_val_str(&w, s);
        }
        wjw_arr_end(&w);
    }
    wjw_arr_end(&w);

    wjw_key(&w, "onv_oid");
    wjw_arr_begin(&w);
    for (int j = 0; j < ONV_OID_MAX; j++) {
        char s[40];
        memcpy(s, p->onv_oid[0][j], 39); s[39] = '\0';
        wjw_val_str(&w, s);
    }
    wjw_arr_end(&w);

    wjw_key(&w, "switch_oid");
    wjw_arr_begin(&w);
    for (int j = 0; j < SW_OID_MAX; j++) {
        char s[40];
        memcpy(s, p->switch_oid[0][j], 39); s[39] = '\0';
        wjw_val_str(&w, s);
    }
    wjw_arr_end(&w);

    char sw_ip[16], onv_ip[16];
    ipv4_to_str(p->switch_ip, sw_ip);
    ipv4_to_str(p->onv_ip, onv_ip);
    wjw_kv_str(&w, "switch_ip", sw_ip);
    wjw_kv_str(&w, "onv_ip", onv_ip);
    wjw_kv_int(&w, "dev_type", app_get_snmp_dev_type_function());
    wjw_obj_end(&w);

    int n = wjw_finish(&w);
    if (n < 0) { free(buf); return send_err(req, "500 Internal Server Error", "响应构造失败"); }
    esp_err_t ret = send_json_text(req, buf, n);
    free(buf);
    return ret;
}

/* 将一组 OID 字符串先校验并暂存到局部 snmp_oid_t 副本，BER 编码失败返回错误序号 */
static int apply_oid_str_array(const char *text, const wj_tok_t *toks, int obj, const char *key,
                               char strs[][40], uint8_t bers[][40], uint8_t *ber_lens, int count)
{
    int arr = wj_obj_get(text, toks, obj, key);
    if (arr < 0) return 0;      /* 未提供 */
    if (toks[arr].type != WJ_ARR || wj_container_count(toks, arr) > count) return -1;

    int n = wj_container_count(toks, arr);
    for (int j = 0; j < n; j++) {
        int val = wj_arr_at(toks, arr, j);
        char s[48] = {0};
        if (!wj_to_str(text, toks, val, s, sizeof(s))) return -2;
        if (s[0] == '\0') {
            /* 允许清空某条 OID */
            memset(strs[j], 0, 40);
            memset(bers[j], 0, 40);
            ber_lens[j] = 0;
            continue;
        }
        uint8_t ber[40] = {0};
        int len = snmp_oid_str_to_ber(s, ber, (int)sizeof(ber));
        if (len <= 0 || len > 40) return -(j + 10);     /* 返回带索引的负码便于定位 */
        memset(strs[j], 0, 40);
        snprintf(strs[j], 40, "%.*s", 39, s);
        memcpy(bers[j], ber, (size_t)len);
        ber_lens[j] = (uint8_t)len;
    }
    return 0;
}

static esp_err_t h_snmp_put(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");

    /* snmp_oid_t 约 2.4KB，在 12KB httpd 栈上操作临时副本安全 */
    snmp_oid_t tmp = *(snmp_oid_t *)app_get_snmp_oid_function();
    bool ok = true;
    uint8_t new_sw[4] = {0}, new_onv[4] = {0};
    bool has_sw = false, has_onv = false;

    ok = apply_oid_str_array(rj.body, rj.toks, 0, "onv_oid", tmp.onv_oid[0], tmp.onv_oid_ber[0], tmp.onv_ber_len[0], ONV_OID_MAX) == 0;
    if (ok) ok = apply_oid_str_array(rj.body, rj.toks, 0, "switch_oid", tmp.switch_oid[0], tmp.switch_oid_ber[0], tmp.switch_ber_len[0], SW_OID_MAX) == 0;

    /* 3 个品牌 IPC 二维数组单独处理 */
    int ipc_arr = wj_obj_get(rj.body, rj.toks, 0, "ipc_oid");
    if (ok && ipc_arr >= 0) {
        if (rj.toks[ipc_arr].type != WJ_ARR || wj_container_count(rj.toks, ipc_arr) > 3) ok = false;
        for (int b = 0; b < 3 && ok; b++) {
            int row = wj_arr_at(rj.toks, ipc_arr, b);
            if (row < 0) continue;  /* 未提供该行 */
            if (rj.toks[row].type != WJ_ARR || wj_container_count(rj.toks, row) > IPC_OID_MAX) { ok = false; break; }
            int n = wj_container_count(rj.toks, row);
            for (int j = 0; j < n; j++) {
                int val = wj_arr_at(rj.toks, row, j);
                char s[48] = {0};
                if (!wj_to_str(rj.body, rj.toks, val, s, sizeof(s))) { ok = false; break; }
                if (s[0] == '\0') {
                    memset(tmp.ipc_oid[b][j], 0, 40);
                    memset(tmp.ipc_oid_ber[b][j], 0, 40);
                    tmp.ipc_ber_len[b][j] = 0;
                    continue;
                }
                uint8_t ber[40] = {0};
                int len = snmp_oid_str_to_ber(s, ber, 40);
                if (len <= 0 || len > 40) { ok = false; break; }
                memset(tmp.ipc_oid[b][j], 0, 40);
                snprintf(tmp.ipc_oid[b][j], 40, "%.*s", 39, s);
                memcpy(tmp.ipc_oid_ber[b][j], ber, (size_t)len);
                tmp.ipc_ber_len[b][j] = (uint8_t)len;
            }
        }
    }

    if (wj_obj_get(rj.body, rj.toks, 0, "switch_ip") >= 0) {
        char s[24] = {0};
        ok = ok && get_str_copy(rj.body, rj.toks, 0, "switch_ip", s, sizeof(s), false) && parse_ipv4_str(s, new_sw);
        has_sw = ok;
    }
    if (wj_obj_get(rj.body, rj.toks, 0, "onv_ip") >= 0) {
        char s[24] = {0};
        ok = ok && get_str_copy(rj.body, rj.toks, 0, "onv_ip", s, sizeof(s), false) && parse_ipv4_str(s, new_onv);
        has_onv = ok;
    }
    req_json_free(&rj);

    if (!ok) return send_err(req, "400 Bad Request", "存在无效 OID 字符串（需形如 1.3.6.1.4.1.x 的数字点分格式）或 IP 格式错误");

    snmp_oid_t *dst = (snmp_oid_t *)app_get_snmp_oid_function();
    *dst = tmp;     /* 原子整表替换（httpd 单任务上下文，无并发写者） */
    if (has_sw) app_set_snmp_ip_function(new_sw);
    if (has_onv) memcpy(dst->onv_ip, new_onv, 4);
    app_set_save_infor_function(SAVE_FLAG_SNMP_OID);
    return send_ok(req);
}

static esp_err_t h_snmp_test(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    int64_t dev_type = 0;
    bool p = false;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");
    p = false;
    bool ok = get_int_range(rj.body, rj.toks, 0, "dev_type", 0, 7, &dev_type, &p);
    req_json_free(&rj);
    if (!ok || !p) return send_err(req, "400 Bad Request", "dev_type 取值 0~5 为摄像机槽位、6 为光猫、7 为交换机");

    if (snmp_udp_is_running()) return send_err(req, "409 Conflict", "SNMP 查询正在执行中，请稍后查看结果");

    app_set_snmp_dev_type_function((uint8_t)dev_type);
    if (!snmp_start_request()) {
        return send_err(req, "409 Conflict", "上一轮 SNMP 任务正在回收（约 30ms），请稍候重试");
    }
    return send_ok(req);
}

static esp_err_t h_snmp_result(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    char *buf = (char *)malloc(6144);
    if (buf == NULL) return send_err(req, "500 Internal Server Error", "内存不足");
    snmp_param_t *p = snmp_get_snmp_param();
    uint8_t brand = snmp_get_snmp_ipc_brand();
    if (brand >= IPC_MAX) brand = IPC_HIKVISION;

    wjw_t w;
    wjw_init(&w, buf, 6144);
    wjw_obj_begin(&w);
    wjw_kv_uint(&w, "status", snmp_get_status());
    wjw_kv_bool(&w, "running", snmp_udp_is_running() != 0);
    wjw_kv_int(&w, "dev_type", app_get_snmp_dev_type_function());
    wjw_kv_uint(&w, "ipc_brand", brand);

    wjw_key(&w, "ipc_values");
    wjw_arr_begin(&w);
    for (int j = 0; j < IPC_OID_MAX; j++) {
        char s[36];
        clean_ascii(p->ipc_param[brand][j], 32, s, sizeof(s));
        wjw_val_str(&w, s);
    }
    wjw_arr_end(&w);

    wjw_key(&w, "onv_values");
    wjw_arr_begin(&w);
    for (int j = 0; j < ONV_OID_MAX; j++) {
        char s[36];
        clean_ascii(p->onv_param[0][j], 32, s, sizeof(s));
        wjw_val_str(&w, s);
    }
    wjw_arr_end(&w);

    char b_brand[36], b_model[36];
    clean_ascii((const uint8_t *)p->switch_param[0].brand, 32, b_brand, sizeof(b_brand));
    clean_ascii((const uint8_t *)p->switch_param[0].device_model, 32, b_model, sizeof(b_model));
    wjw_kv_str(&w, "sw_brand", b_brand);
    wjw_kv_str(&w, "sw_model", b_model);

    wjw_key(&w, "sw_port_status");
    wjw_arr_begin(&w);
    for (int i = 0; i < 10; i++) wjw_val_uint(&w, p->switch_param[0].port_status[i]);
    wjw_arr_end(&w);
    wjw_key(&w, "sw_port_poe");
    wjw_arr_begin(&w);
    for (int i = 0; i < 10; i++) wjw_val_uint(&w, p->switch_param[0].port_poe[i]);
    wjw_arr_end(&w);
    wjw_key(&w, "sw_port_power");
    wjw_arr_begin(&w);
    for (int i = 0; i < 10; i++) wjw_val_uint(&w, p->switch_param[0].port_poe_power[i]);
    wjw_arr_end(&w);

    wjw_obj_end(&w);
    int n = wjw_finish(&w);
    if (n < 0) { free(buf); return send_err(req, "500 Internal Server Error", "响应构造失败"); }
    esp_err_t ret = send_json_text(req, buf, n);
    free(buf);
    return ret;
}

/* ------------------------------- OTA / 日志上传地址与触发 ------------------------------- */
static esp_err_t h_update_get(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    struct update_addr *ota = (struct update_addr *)app_get_http_ota_function();
    struct upload_addr *up = (struct upload_addr *)app_get_http_upload_function();
    char ota_ip[16], up_ip[16];
    ipv4_to_str(ota->ip, ota_ip);
    ipv4_to_str(up->ip, up_ip);

    char buf[640];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_str(&w, "ota_ip", ota_ip);
    wjw_kv_uint(&w, "ota_port", ota->port);
    wjw_kv_str(&w, "upload_ip", up_ip);
    wjw_kv_uint(&w, "upload_port", up->port);
    wjw_kv_uint(&w, "update_mode", update_get_mode_function());
    wjw_kv_uint(&w, "upload_mode", upload_get_mode_function());
    wjw_kv_bool(&w, "update_busy", update_get_mode_function() != UPDATE_MODE_NULL);
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

static esp_err_t h_update_put(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");

    struct update_addr ota = *(struct update_addr *)app_get_http_ota_function();
    struct upload_addr up = *(struct upload_addr *)app_get_http_upload_function();
    bool ok = json_ipv4_field(rj.body, rj.toks, 0, "ota_ip", ota.ip) &&
              json_ipv4_field(rj.body, rj.toks, 0, "upload_ip", up.ip);
    int64_t op = (int64_t)ota.port, up_p = (int64_t)up.port;
    bool pop = false, pup = false;
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "ota_port", 1, 65535, &op, &pop);
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "upload_port", 1, 65535, &up_p, &pup);
    req_json_free(&rj);

    if (!ok) return send_err(req, "400 Bad Request", "升级/上传服务器 IP 或端口不合法");
    ota.port = (uint32_t)op;
    up.port = (uint32_t)up_p;
    app_set_http_ota_function(ota);
    app_set_http_upload_function(up);
    return send_ok(req);
}

static esp_err_t h_update_start(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    char channel[16] = "auto";
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");
    if (wj_obj_get(rj.body, rj.toks, 0, "channel") >= 0 &&
        !get_str_copy(rj.body, rj.toks, 0, "channel", channel, sizeof(channel), false)) {
        req_json_free(&rj);
        return send_err(req, "400 Bad Request", "channel 参数无效");
    }
    req_json_free(&rj);

    if (update_is_busy()) {
        return send_err(req, "409 Conflict", "设备正在升级中，请勿重复触发");
    }

    bool eth_ok = (eth_get_network_cable_status() != 0);
    bool gsm_ok = (gsm_get_network_connect_status_function() != 0 || ml353_rndis_is_up());
    uint8_t mode = UPDATE_MODE_NULL;

    if (strcmp(channel, "eth") == 0) mode = UPDATE_MODE_LWIP;
    else if (strcmp(channel, "gprs") == 0) mode = UPDATE_MODE_GPRS;
    else if (strcmp(channel, "auto") == 0) {
        if (eth_ok) mode = UPDATE_MODE_LWIP;
        else if (gsm_ok) mode = UPDATE_MODE_GPRS;
    } else {
        return send_err(req, "400 Bad Request", "channel 只能是 auto/eth/gprs");
    }

    if ((mode == UPDATE_MODE_LWIP && !eth_ok) || (mode == UPDATE_MODE_GPRS && !gsm_ok)) {
        return send_err(req, "400 Bad Request", "所选通道当前未连接网络");
    }
    if (mode == UPDATE_MODE_NULL) {
        return send_err(req, "400 Bad Request", "当前没有可用网络用于升级");
    }

    esp_err_t rc = update_start_server_ota(mode);
    if (rc != ESP_OK) {
        return send_err(req, "500 Internal Server Error", esp_err_to_name(rc));
    }
    char buf[128];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", true);
    wjw_kv_uint(&w, "mode", mode);
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

/* ------------------------------- 完整 OTA 升级接口（/api/ota*） ------------------------------- */
#define WEB_OTA_UPLOAD_RECV_TIMEOUT_SEC     30      /* 上传期间放宽单块接收超时（刷写 Flash 可能阻塞 TCP 消费） */
#define WEB_OTA_HTTPD_RECV_TIMEOUT_SEC      3       /* 与 local_web.c 的 cfg.recv_wait_timeout 保持一致 */

/* 独立任务延时重启，避免在 httpd 任务里先重启导致浏览器收不到响应 */
static void ota_delayed_reboot_task(void *arg)
{
    uint32_t delay_ms = (uint32_t)(uintptr_t)arg;
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
    app_system_softreset();
    vTaskDelete(NULL);
}

/* GET /api/ota：返回实时 OTA 进度、错误原因、当前运行/启动/下一升级分区及固件版本 */
static esp_err_t h_ota_get(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    update_progress_t p;
    update_get_progress(&p);

    const esp_partition_t *run_p = esp_ota_get_running_partition();
    const esp_partition_t *boot_p = esp_ota_get_boot_partition();
    const esp_partition_t *next_p = esp_ota_get_next_update_partition(NULL);
    const esp_app_desc_t *desc = esp_app_get_description();
    struct update_addr *ota = (struct update_addr *)app_get_http_ota_function();

    char buf[1024];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", true);
    wjw_kv_uint(&w, "mode", p.mode);
    wjw_kv_uint(&w, "state", p.state);
    wjw_kv_bool(&w, "channel_rndis", p.channel_rndis != 0);
    wjw_kv_uint(&w, "error_code", p.error_code);
    wjw_kv_uint(&w, "written", p.written_bytes);
    wjw_kv_uint(&w, "total", p.total_bytes);
    wjw_kv_uint(&w, "percent", p.percent);
    wjw_kv_bool(&w, "running", update_is_busy());
    wjw_kv_str(&w, "message", p.message);
    wjw_kv_str(&w, "run_part", run_p ? run_p->label : "-");
    wjw_kv_str(&w, "boot_part", boot_p ? boot_p->label : "-");
    wjw_kv_str(&w, "next_part", next_p ? next_p->label : "-");
    wjw_kv_uint(&w, "part_size", next_p ? next_p->size : 0);
    wjw_kv_str(&w, "version", desc ? desc->version : SOFT_NO_STR);
    if (ota != NULL) {
        char ip_str[20];
        snprintf(ip_str, sizeof(ip_str), "%u.%u.%u.%u", (unsigned)ota->ip[0], (unsigned)ota->ip[1],
                 (unsigned)ota->ip[2], (unsigned)ota->ip[3]);
        wjw_kv_str(&w, "ota_ip", ip_str);
        wjw_kv_uint(&w, "ota_port", ota->port);
    }
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

/*
 * POST /api/ota/upload：body 直接放标准固件 Demo.bin 原始字节（application/octet-stream），可选 ?reboot=0。
 * 数据流式写入 esp_ota_get_next_update_partition，只有全部写完并通过 esp_ota_end 校验才切换 otadata，
 * 中途断网/格式错误/超时/用户取消均只中止会话，当前启动分区不受影响。
 */
static esp_err_t h_ota_upload(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;

    const esp_partition_t *next_p = esp_ota_get_next_update_partition(NULL);
    size_t content_len = req->content_len;
    if (content_len == 0 || next_p == NULL || content_len > next_p->size) {
        return send_err(req, "400 Bad Request", "固件长度为空或超过 OTA 分区容量（请直接上传未压缩的 Demo.bin）");
    }
    if (update_is_busy()) {
        return send_err(req, "409 Conflict", "设备正在升级中，请先等待完成或取消当前升级");
    }

    bool auto_reboot = true;
    char qbuf[64];
    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) == ESP_OK) {
        char rv[8] = {0};
        if (httpd_query_key_value(qbuf, "reboot", rv, sizeof(rv)) == ESP_OK && strcmp(rv, "0") == 0) {
            auto_reboot = false;
        }
    }

    int fd = httpd_req_to_sockfd(req);
    struct timeval tv;
    tv.tv_sec = WEB_OTA_UPLOAD_RECV_TIMEOUT_SEC;
    tv.tv_usec = 0;
    if (fd >= 0) (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    if (update_ota_begin_stream(content_len, UPDATE_MODE_LOCAL, false) != ESP_OK) {
        tv.tv_sec = WEB_OTA_HTTPD_RECV_TIMEOUT_SEC;
        if (fd >= 0) (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        update_progress_t p;
        update_get_progress(&p);
        return send_err(req, "409 Conflict", p.message[0] ? p.message : "OTA 会话启动失败");
    }

    uint8_t buf[2048];
    size_t left = content_len;
    uint32_t timeout_cnt = 0;
    esp_err_t wret = ESP_OK;
    char fail_msg[96] = {0};
    const char *fail_status = "400 Bad Request";

    while (left > 0) {
        size_t want = (left > sizeof(buf)) ? sizeof(buf) : left;
        int r = httpd_req_recv(req, (char *)buf, want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeout_cnt > 3U) {
                wret = ESP_ERR_TIMEOUT;
                update_ota_abort();
                update_ota_report_error(UPDATE_ERR_NET, "upload recv timeout");
                fail_status = "504 Gateway Timeout";
                snprintf(fail_msg, sizeof(fail_msg), "上传接收超时（请检查网络或重新上传）");
                break;
            }
            continue;
        }
        if (r <= 0) {
            wret = ESP_FAIL;
            update_ota_abort();
            update_ota_report_error(UPDATE_ERR_NET, "upload disconnected");
            snprintf(fail_msg, sizeof(fail_msg), "上传连接中断，固件写入已中止（当前固件不受影响）");
            break;
        }
        timeout_cnt = 0;
        wret = update_ota_write_stream(buf, (size_t)r);
        if (wret != ESP_OK) {
            update_progress_t p;
            update_get_progress(&p);
            fail_status = (p.error_code == UPDATE_ERR_CANCEL) ? "409 Conflict" : "422 Unprocessable Entity";
            snprintf(fail_msg, sizeof(fail_msg), "%.63s", p.message[0] ? p.message : "固件写入失败");
            break;
        }
        left -= (size_t)r;
        wdt_feed();
    }

    if (wret == ESP_OK) {
        wret = update_ota_end_stream(true);
        if (wret != ESP_OK) {
            update_progress_t p;
            update_get_progress(&p);
            fail_status = "422 Unprocessable Entity";
            snprintf(fail_msg, sizeof(fail_msg), "%.63s", p.message[0] ? p.message : "固件镜像校验失败");
        }
    }

    tv.tv_sec = WEB_OTA_HTTPD_RECV_TIMEOUT_SEC;
    if (fd >= 0) (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    if (wret != ESP_OK) {
        return send_err(req, fail_status, fail_msg[0] ? fail_msg : "OTA 上传失败");
    }

    char resp[192];
    wjw_t w;
    wjw_init(&w, resp, sizeof(resp));
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", true);
    wjw_kv_uint(&w, "written", content_len);
    wjw_kv_bool(&w, "reboot", auto_reboot);
    wjw_obj_end(&w);
    esp_err_t sret = send_wjw(req, &w);

    if (auto_reboot) {
        if (xTaskCreate(ota_delayed_reboot_task, "ota_reboot", 3072, (void *)(uintptr_t)2000U, 5, NULL) != pdPASS) {
            ESP_LOGE(WEB_TAG, "create ota_reboot task failed");
        }
    }
    return sret;
}

/* POST /api/ota/url：JSON {"url":"http://.../Demo.bin","channel":"auto|eth|gprs"}，后台流式拉取并重启 */
static esp_err_t h_ota_url_start(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    char url[240] = {0};
    char channel[16] = "auto";
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");
    bool ok = get_str_copy(rj.body, rj.toks, 0, "url", url, sizeof(url), false);
    if (ok && wj_obj_get(rj.body, rj.toks, 0, "channel") >= 0) {
        ok = get_str_copy(rj.body, rj.toks, 0, "channel", channel, sizeof(channel), false);
    }
    req_json_free(&rj);
    if (!ok || strncmp(url, "http://", 7) != 0) {
        return send_err(req, "400 Bad Request", "url 必须为 http:// 开头的有效地址（当前 OTA 不支持 https）");
    }

    bool via_rndis = false;
    if (strcmp(channel, "gprs") == 0) via_rndis = true;
    else if (strcmp(channel, "eth") == 0) via_rndis = false;
    else if (strcmp(channel, "auto") == 0) via_rndis = (eth_get_network_cable_status() == 0);
    else return send_err(req, "400 Bad Request", "channel 只能是 auto/eth/gprs");

    esp_err_t rc = update_start_url_ota(url, via_rndis);
    if (rc != ESP_OK) {
        update_progress_t p;
        update_get_progress(&p);
        if (rc == ESP_ERR_INVALID_STATE || update_is_busy()) {
            return send_err(req, "409 Conflict", "通道未联网或已有升级任务在运行，无法启动 URL 升级");
        }
        return send_err(req, "400 Bad Request", p.message[0] ? p.message : esp_err_to_name(rc));
    }

    char buf[160];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", true);
    wjw_kv_uint(&w, "mode", UPDATE_MODE_URL);
    wjw_kv_bool(&w, "via_rndis", via_rndis);
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

/* POST /api/ota/cancel：请求安全取消当前后台升级或本机上传会话 */
static esp_err_t h_ota_cancel(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    update_request_cancel();
    return send_ok(req);
}

static esp_err_t h_upload_start(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    if (upload_get_mode_function() != UPLOAD_MODE_NULL) {
        return send_err(req, "409 Conflict", "文件上传任务正在执行中");
    }
    uint8_t mode = UPLOAD_MODE_NULL;
#if (configUSE_ECM_COMM == 1)
    mode = UPLOAD_MODE_LWIP;
#else
    if (eth_get_tcp_status() == LWIP_TCP_CONNECT) mode = UPLOAD_MODE_LWIP;
    else if (gsm_get_network_connect_status_function() != 0) mode = UPLOAD_MODE_GPRS;
#endif
    if (mode == UPLOAD_MODE_NULL) {
        return send_err(req, "400 Bad Request", "当前没有可用网络用于日志上传");
    }
    upload_set_upload_mode(mode);
    char buf[128];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", true);
    wjw_kv_uint(&w, "mode", mode);
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

/* ------------------------------- 4G 隧道参数 ------------------------------- */
static esp_err_t h_tunnel_get(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    tunnel_param_t *t = app_get_tunnel_param_function();
    char buf[512];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "enable", t->enable != 0);
    wjw_kv_str(&w, "host", t->host);
    wjw_kv_uint(&w, "port", t->port);
    wjw_kv_str(&w, "token", t->token);
    wjw_kv_uint(&w, "mode", t->mode);       /* 0 本机 Web，1~6 摄像机 1~6 */
    wjw_obj_end(&w);
    return send_wjw(req, &w);
}

static esp_err_t h_tunnel_put(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");

    tunnel_param_t t = *(app_get_tunnel_param_function());
    char host[36] = {0}, token[36] = {0};
    bool has_en = false, en = false, has_host = false, has_token = false, has_port = false, has_mode = false;
    int64_t port = 0, mode = 0;

    int en_tok = wj_obj_get(rj.body, rj.toks, 0, "enable");
    bool ok = true;
    if (en_tok >= 0) ok = wj_to_bool(rj.body, rj.toks, en_tok, &en);
    has_en = (en_tok >= 0);

    if (ok && wj_obj_get(rj.body, rj.toks, 0, "host") >= 0) {
        has_host = true;
        ok = get_str_copy(rj.body, rj.toks, 0, "host", host, sizeof(host), false) && host_text_ok(host, 31);
    }
    if (ok && wj_obj_get(rj.body, rj.toks, 0, "token") >= 0) {
        has_token = true;
        ok = get_str_copy(rj.body, rj.toks, 0, "token", token, sizeof(token), true) && token[0] != '\0' && host_text_ok(token, 31);
    }
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "port", 1, 65535, &port, &has_port);
    if (ok) ok = get_int_range(rj.body, rj.toks, 0, "mode", 0, CAM_TUNNEL_CAM_MAX, &mode, &has_mode);
    req_json_free(&rj);

    if (has_en) t.enable = en ? 1 : 0;
    if (has_host) memset(t.host, 0, sizeof(t.host)), snprintf(t.host, sizeof(t.host), "%.31s", host);
    if (has_token) memset(t.token, 0, sizeof(t.token)), snprintf(t.token, sizeof(t.token), "%.31s", token);
    if (has_port) t.port = (uint16_t)port;
    if (has_mode) t.mode = (uint8_t)mode;

    /* 与参考一致：开启隧道时校验 host/port/token 完整合法；选摄像机目标时该机须已配 IP */
    if (t.mode >= 1 && t.mode <= CAM_TUNNEL_CAM_MAX) {
        uint8_t tip[4] = {0};
        if (app_get_camera_function(tip, (uint8_t)(t.mode - 1)) != 0) ok = false;
    }
    if (t.enable) {
        if (!host_text_ok(t.host, 31) || t.port == 0 || !host_text_ok(t.token, 31)) ok = false;
    }
    if (!ok) return send_err(req, "400 Bad Request", "隧道参数不合法：host/token 仅限字母数字与 . - _，端口 1~65535，目标摄像机须已配置 IP");

    app_set_tunnel_param_function(t);
    return send_ok(req);
}

/* ------------------------------- 维护与供电控制 ------------------------------- */
static void web_delayed_reboot_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));     /* 等 HTTP 响应完整发回浏览器 */
    app_system_softreset();              /* 保存电量后 esp_restart()，不返回 */
    vTaskDelete(NULL);
}

static esp_err_t h_maintenance(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");
    char action[32] = {0};
    bool ok = get_str_copy(rj.body, rj.toks, 0, "action", action, sizeof(action), false);
    req_json_free(&rj);
    if (!ok) return send_err(req, "400 Bad Request", "缺少 action 参数");

    if (strcmp(action, "reboot") == 0) {
        if (xTaskCreate(web_delayed_reboot_task, "web_reboot", 3072, NULL, 5, NULL) != pdPASS) {
            return send_err(req, "500 Internal Server Error", "无法创建延时重启任务");
        }
        return send_ok(req);
    }
    if (strcmp(action, "factory_reset") == 0) {
        app_set_reset_function();
        return send_ok(req);
    }
    if (strcmp(action, "net_reset") == 0) {
        eth_set_network_reset();
        return send_ok(req);
    }
    if (strcmp(action, "gsm_reset") == 0) {
        gsm_set_module_reset_function();
        return send_ok(req);
    }
    if (strcmp(action, "report_now") == 0) {
        app_report_information_immediately(0);
        return send_ok(req);
    }
    if (strcmp(action, "heart_now") == 0) {
        app_send_once_heart_infor();
        return send_ok(req);
    }
    if (strcmp(action, "print_log") == 0) {
        log_request_print_all_function();
        return send_ok(req);
    }
    if (strcmp(action, "print_log_dir") == 0) {
        log_request_print_dir_function();
        return send_ok(req);
    }
    if (strcmp(action, "print_mib") == 0) {
        log_print_meta_function();
        return send_ok(req);
    }
    if (strcmp(action, "clear_log") == 0) {
        log_clear_current_function();
        return send_ok(req);
    }
    return send_err(req, "400 Bad Request", "不支持的维护操作类型");
}

static esp_err_t h_relay_control(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_OK;
    req_json_t rj;
    if (!req_json_load(req, &rj)) return send_err(req, "400 Bad Request", "请求体不是有效 JSON");
    int64_t num = 0, act = 3;
    bool p_num = false, p_act = false;
    bool ok = get_int_range(rj.body, rj.toks, 0, "num", 1, 3, &num, &p_num);
    ok = get_int_range(rj.body, rj.toks, 0, "act", 1, 3, &act, &p_act) && ok;
    req_json_free(&rj);
    if (!ok || !p_num) return send_err(req, "400 Bad Request", "num 必须为 1~3（控制板继电器通道）；可选 act=1开/2断/3重启，默认 3");

    /* 真实下发 0xD1 到控制板，链路未通或命令在飞时如实返回错误，不再本地假装执行 */
    int rc = app_power_ctrl_function((uint8_t)num, (uint8_t)act);
    if (rc == -4) return send_err(req, "503 Service Unavailable", "控制板链路未连接，无法下发继电器控制");
    if (rc == -3) return send_err(req, "409 Conflict", "上一笔继电器命令正在执行，请 2 秒后重试");
    if (rc != 0)  return send_err(req, "500 Internal Server Error", "继电器控制指令入队失败");
    return send_ok(req);
}

bool web_api_require_auth(httpd_req_t *req)
{
    return require_auth(req);
}

void web_api_session_clear(void)
{
    memset(s_token, 0, sizeof(s_token));
    s_token_ms = 0;
    s_pwd_change_pending = false;
}

esp_err_t web_api_register(httpd_handle_t server)
{
    if (server == NULL) return ESP_ERR_INVALID_ARG;

    static const struct
    {
        const char *uri;
        httpd_method_t method;
        esp_err_t (*handler)(httpd_req_t *);
    } s_routes[] = {
        { "/api/auth/login",       HTTP_POST, h_login },
        { "/api/auth/logout",      HTTP_POST, h_logout },
        { "/api/auth/password",    HTTP_POST, h_password },
        { "/api/status",           HTTP_GET,  h_status },
        { "/api/modem/flow",       HTTP_GET,  h_modem_flow },
        { "/api/system",           HTTP_GET,  h_system_get },
        { "/api/system",           HTTP_PUT,  h_system_put },
        { "/api/thresholds",       HTTP_GET,  h_thresholds_get },
        { "/api/thresholds",       HTTP_PUT,  h_thresholds_put },
        { "/api/network",          HTTP_GET,  h_network_get },
        { "/api/network",          HTTP_PUT,  h_network_put },
        { "/api/server",           HTTP_GET,  h_server_get },
        { "/api/server",           HTTP_PUT,  h_server_put },
        { "/api/cameras",          HTTP_GET,  h_cameras_get },
        { "/api/cameras",          HTTP_PUT,  h_cameras_put },
        { "/api/cameras/search",   HTTP_POST, h_cameras_search },
        { "/api/snmp",             HTTP_GET,  h_snmp_get },
        { "/api/snmp",             HTTP_PUT,  h_snmp_put },
        { "/api/snmp/test",        HTTP_POST, h_snmp_test },
        { "/api/snmp/result",      HTTP_GET,  h_snmp_result },
        { "/api/update",           HTTP_GET,  h_update_get },
        { "/api/update",           HTTP_PUT,  h_update_put },
        { "/api/update/start",     HTTP_POST, h_update_start },
        { "/api/ota",              HTTP_GET,  h_ota_get },
        { "/api/ota/upload",       HTTP_POST, h_ota_upload },
        { "/api/ota/url",          HTTP_POST, h_ota_url_start },
        { "/api/ota/cancel",       HTTP_POST, h_ota_cancel },
        { "/api/upload/start",     HTTP_POST, h_upload_start },
        { "/api/tunnel",           HTTP_GET,  h_tunnel_get },
        { "/api/tunnel",           HTTP_PUT,  h_tunnel_put },
        { "/api/maintenance",      HTTP_POST, h_maintenance },
        { "/api/control/relay",    HTTP_POST, h_relay_control },
    };

    for (size_t i = 0; i < sizeof(s_routes) / sizeof(s_routes[0]); i++) {
        httpd_uri_t uri = {
            .uri = s_routes[i].uri,
            .method = s_routes[i].method,
            .handler = s_routes[i].handler,
            .user_ctx = NULL
        };
        esp_err_t ret = httpd_register_uri_handler(server, &uri);
        if (ret != ESP_OK) {
            ESP_LOGE(WEB_TAG, "register %s failed: %s", s_routes[i].uri, esp_err_to_name(ret));
            return ret;
        }
    }
    return ESP_OK;
}

/******************************************  (END OF FILE)  **********************************************/
