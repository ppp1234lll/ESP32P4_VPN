/*
*********************************************************************************************************
*    函 数 名: Web 全参数对齐接口实现
*    功能说明: web_param_api.c（与单片机参考工程 index.shtml 的 21 个业务页参数、键名、下拉选项一一对应的
*              ESP32 风格 REST 接口；所有参数读写落到本工程真实 app_* / det_* / 驱动 / NVS 接口）
*    形    参: V1.0
*    返 回 值: GET /api/mcu/page?p=<btntype> 查询页面参数；POST /api/mcu/cmd 执行保存与按钮动作；
*              GET /api/mcu/photo.jpg 获取最近一张拍照 JPEG
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       新建文件：覆盖单片机全部 21 个页签（系统参数/电量36项/开关8路/传感器9项/
*                                      控制器25项/阈值16项含直流与箱门时段/北斗定位/系统配置/无线网络13项/
*                                      有线网络10项含交换机IP/摄像头参数/摄像机账号/4G隧道含统计/拍照测试
*                                      UVC实拍存SD/加密配置NVS持久化/平台配置含备份只读4项/服务器/SD存储
*                                      13项真实SDMMC与FAT容量数据/SNMP配置30项/SNMP测试/系统操作13按钮）
*        V1.1    2026-12-28   --       SD存储容量查询由 statvfs（IDF 中为 ENOSYS 空桩）改为 esp_vfs_fat_info，并加入 fatfs/vfs 依赖
*        V1.2    2026-12-28   --       无线网络页改读 gsm_flow 快照（不再由 httpd 直接发 AT 指令）；新增 4G 流程刷新/复位/重拨指令
*        V1.3    2026-12-28   --       加密配置出厂默认对齐参考 crypto_get_default_param（enable=0/alg=SM4/ECB/
*                                      默认测试密钥与 IV），当前算法按 crypto_alg_name 规则显示
*        V1.4    2026-12-28   --       save_tunnel 中 host/token 拷贝加 %.31s 精度限定修复
*                                      -Werror=format-truncation；删除未使用的局部变量 ret
*        V1.5    2026-12-29   --       系统配置页密码字段 d 改用 web_api_password_strength_ok（8~12 位含大小写
*                                      字母与数字），与首次登录强制改密及参考 set_save 校验规则保持一致
*        V1.6    2026-12-29   --       设备名称 c 允许留空（对齐参考 httpd_cgi.c 直接 urldecode 写入，不强制非空），
*                                      仅保留长度须小于 52 字节的限制
*        V1.7    2026-12-29   --       放宽保存非空限制：平台内外网地址 D/F 与升级/上传地址 ba/bg 允许留空；
*                                      隧道关闭时 tun_host/tun_token 允许留空（开启时仍强制非空）；对齐参考
*                                      atoi 行为，空数值统一按 0 处理、空 IP 统一按 0.0.0.0 处理
*        V1.8    2026-12-29   --       mp_req_load 去掉 POST body 超时重试 3 次（原最坏阻塞 httpd 4 个读超时
*                                      周期），超时立即返回失败，配合 httpd recv_wait_timeout=3s 防慢连接拖死全站
*        V1.9    2026-12-31   --       拍照测试 photo_take 改为异步触发 camera_photo（抓拍存 SD + 上传平台），
*                                      cameraPhoto 查询增加 photo_busy/upload_state/upload_ret 字段
*        V1.10   2026-12-31   --       photo_take 返回提示按 configUSE_PHOTO_UPLOAD 宏区分（宏为 0 时仅提示保存到 SD 卡）
*        V1.11   2026-12-31   --       VACollection / sensorCollection 改直读 ctrl_board 状态镜像（不再引用已删除的
*                                     det 传感器/电量 getter），无有效值显 "--"；门状态文案修正为控制板口径 1=关 2=开；
*                                     控制板仅 3 路支路，第 4~8 路标“不支持”
*        V1.12   2026-12-31   --       删除开关页 s_sw_pulse_until_ms 假状态，sw1~sw3 直读控制板 RELAY 镜像；
*                                     switch 命令改经 app_power_ctrl_function 下发真实 0xD1，失败返回对应错误码；
*                                     防雷器状态改查控制板 ERR 中 0x30700000（防雷失效）故障码，删除 app_get_ln_status 桩
*        V1.13   2026-12-31   --       switch 命令支持每路三动作 swN_act=1开/2关/3重启（兼容旧 swN_switch=1 等同重启），
*                                     经 app_power_ctrl_function 下发 0xD1 status=1/0/2；提示语区分动作与失败通道
*        V1.14   2026-12-31   --       4G 隧道页适配 raw 隧道：去掉“当前4G为AT模式，隧道转发未启用”旧提示；新增
*                                     tun_streams（当前并发路数，取 cam_tunnel_get_stat）
*        V1.14   2026-12-31   --       纠正 DS 门状态映射：按采集板源码实证 1=开 / 2=关（原误按 T113 文档写成 1关/2开，
*                                     导致开门 DS=1 显示成“关闭”）；同页去掉 dcin 写死 0.00（宏关显示“不支持”）、
*                                     水浸未收到事件前显 "--" 不冒称正常；防雷优先按控制板 SPD（2=失效/1=正常）显示
*        V1.15   2027-01-01   --       新增 4G 流程页 modem_sim1/modem_sim2 指令：调用 gsm_request_sim_switch 异步切换
*                                      SIM1 外置插卡 / SIM2 贴片卡（切换后重新选卡注册并持久化首选卡槽）
*        V1.16   2027-01-01   --       4G 隧道页 tun_target 改为只读自动同步：忽略保存请求中的 tun_target 且不再
*                                      因目标摄像机 IP 校验阻塞隧道参数保存（当前值由 cam_tunnel link_open 同步）
*        V1.17   2027-01-01   --       系统操作 updatelwip/updategprs 改用 update_start_server_ota 并检查返回码，
*                                      启动失败如实返回 400 错误而非误报“已触发”
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"
#include "web_api.h"
#include "web_param_api.h"
#include "web_json.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "nvs.h"
#include "sdcard.h"
#include "ml353_rndis.h"
#include "lwip/ip4_addr.h"
#include "bsp_elock.h"
#include "gps.h"
#include "cam_tunnel.h"
#include "snmp_udp.h"
#include "start.h"
#include "update.h"
#include "upload.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <stdarg.h>
#include <dirent.h>
#include "esp_vfs_fat.h"

#define MP_TAG                  "web_param"
#define MP_PAGE_BUF_SIZE        (24 * 1024)     /* 单页 JSON 响应缓冲（堆分配，不占 httpd 栈） */
#define MP_BODY_MAX             (16 * 1024)     /* POST 请求体最大长度（覆盖 30 条 SNMP OID） */
#define MP_TOKENS_MAX           2048
#define MP_CAM_NUM              6               /* 本工程 carema_t 摄像机槽位数（0~5） */
#define MP_RELAY_UI_NUM         8               /* 单片机界面继电器开关个数（对齐界面用，实际输出为 RELAY_NUM=6） */
#define MP_NVS_NS               "web_cfg"
#define MP_NVS_KEY_CRYPTO       "crypto_cfg"
#define MP_CRYPTO_MAGIC         0x43525931UL

/* ------------------------------- 本地持久化扩展配置（加密配置页） ------------------------------- */
typedef struct
{
    uint32_t magic;
    uint8_t  enable;            /* crypto_en: 0关 1开 */
    uint8_t  alg;               /* crypto_alg: 0关闭 1SM4 */
    uint8_t  mode;              /* crypto_mode: 0=ECB 1=CBC */
    uint8_t  reserved;
    char     key_hex[33];       /* 32 位 hex 字符串 */
    char     iv_hex[33];        /* 32 位 hex 字符串 */
} mp_crypto_cfg_t;

/* 与参考 crypto_get_default_param 一致：默认关闭，算法 SM4-ECB，16 字节默认测试密钥的 hex */
static mp_crypto_cfg_t s_crypto = {
    MP_CRYPTO_MAGIC, 0, 1, 0, 0,
    "31323334353637383930616263646566",
    "00000000000000000000000000000000"
};
static bool s_crypto_loaded = false;
static uint32_t s_sd_mount_retry_ms = 0;

/* ------------------------------- 通用 JSON/HTTP 辅助函数 ------------------------------- */
static esp_err_t mp_send_json(httpd_req_t *req, const char *status, const char *json, int len)
{
    if (status != NULL) httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, len);
}

static esp_err_t mp_send_wjw(httpd_req_t *req, wjw_t *w)
{
    int n = wjw_finish(w);
    if (n < 0) {
        mp_send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"响应缓冲不足\"}", -1);
        return ESP_FAIL;
    }
    return mp_send_json(req, NULL, w->buf, n);
}

static esp_err_t mp_send_msg(httpd_req_t *req, const char *msg)
{
    char buf[256];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", true);
    wjw_kv_str(&w, "msg", (msg && msg[0]) ? msg : "SUCCESS!");
    wjw_obj_end(&w);
    return mp_send_wjw(req, &w);
}

static esp_err_t mp_send_err(httpd_req_t *req, const char *status, const char *msg)
{
    char buf[384];
    wjw_t w;
    wjw_init(&w, buf, sizeof(buf));
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", false);
    wjw_kv_str(&w, "error", msg ? msg : "请求处理失败");
    wjw_obj_end(&w);
    if (status != NULL) httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    int n = wjw_finish(&w);
    if (n < 0) return ESP_FAIL;
    return httpd_resp_send(req, buf, n);
}

typedef struct
{
    char *body;
    wj_tok_t *toks;
} mp_req_t;

static bool mp_req_load(httpd_req_t *req, mp_req_t *out)
{
    memset(out, 0, sizeof(*out));
    size_t clen = (size_t)req->content_len;
    if (clen == 0 || clen > MP_BODY_MAX) return false;
    char *buf = (char *)malloc(clen + 1U);
    if (buf == NULL) return false;

    size_t off = 0;
    while (off < clen) {
        int r = httpd_req_recv(req, buf + off, clen - off);
        if (r > 0) { off += (size_t)r; continue; }
        /* 超时不重试：避免慢客户端在单线程 httpd 中反复占用读超时 */
        free(buf);
        return false;
    }
    buf[clen] = '\0';

    wj_tok_t *toks = (wj_tok_t *)calloc(MP_TOKENS_MAX, sizeof(wj_tok_t));
    if (toks == NULL) { free(buf); return false; }
    if (!wj_parse(buf, clen, toks, MP_TOKENS_MAX) || toks[0].type != WJ_OBJ) {
        free(buf);
        free(toks);
        return false;
    }
    out->body = buf;
    out->toks = toks;
    return true;
}

static void mp_req_free(mp_req_t *r)
{
    free(r->body);
    free(r->toks);
    memset(r, 0, sizeof(*r));
}

/* 读取字段为字符串：同时兼容 JSON 字符串与数值/布尔 token（前端统一传字符串） */
static bool mp_val_str(const char *text, const wj_tok_t *toks, const char *key, char *out, size_t cap)
{
    int tok = wj_obj_get(text, toks, 0, key);
    if (tok < 0) return false;
    if (toks[tok].type == WJ_STR) {
        return wj_to_str(text, toks, tok, out, cap);
    }
    int64_t v;
    if (wj_to_int64(text, toks, tok, &v)) {
        snprintf(out, cap, "%lld", (long long)v);
        return true;
    }
    bool b = false;
    if (wj_to_bool(text, toks, tok, &b)) {
        snprintf(out, cap, "%d", b ? 1 : 0);
        return true;
    }
    return false;
}

static bool mp_has_key(const char *text, const wj_tok_t *toks, const char *key)
{
    return wj_obj_get(text, toks, 0, key) >= 0;
}

static bool mp_int_val(const char *text, const wj_tok_t *toks, const char *key, long min_v, long max_v, long *out)
{
    char s[32] = {0};
    if (!mp_val_str(text, toks, key, s, sizeof(s))) return false;
    if (s[0] == '\0') { *out = 0; return true; }   /* 对齐参考 atoi("")=0：空数值按 0 处理，不卡非空 */
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < min_v || v > max_v) return false;
    *out = v;
    return true;
}

static bool mp_ipv4(const char *s, uint8_t out[4])
{
    if (s == NULL || out == NULL) return false;
    unsigned int a, b, c, d;
    char tail;
    if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return false;
    if (a > 255U || b > 255U || c > 255U || d > 255U) return false;
    out[0] = (uint8_t)a; out[1] = (uint8_t)b; out[2] = (uint8_t)c; out[3] = (uint8_t)d;
    return true;
}

static bool mp_mac(const char *s, uint8_t mac[6])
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

static bool mp_host_ok(const char *s, size_t max_len)
{
    if (s == NULL) return false;
    size_t n = strlen(s);
    if (n == 0 || n >= max_len) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '.' || c == '-' || c == '_')) return false;
    }
    return true;
}

static bool mp_hex_ok(const char *s, size_t max_len)
{
    size_t n = strlen(s);
    if (n > max_len || (n % 2U) != 0U) return false;
    for (size_t i = 0; i < n; i++) {
        if (!isxdigit((unsigned char)s[i])) return false;
    }
    return true;
}

static void mp_safe_str(char *dst, size_t cap, const char *src)
{
    if (cap == 0) return;
    snprintf(dst, cap, "%s", src ? src : "");
}

static void mp_kv_f(wjw_t *w, const char *key, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    wjw_kv_str(w, key, buf);
}

/* ------------------------------- NVS 扩展配置读写 ------------------------------- */
static void mp_crypto_load_once(void)
{
    if (s_crypto_loaded) return;
    s_crypto_loaded = true;
    nvs_handle_t h;
    if (nvs_open(MP_NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t len = sizeof(s_crypto);
    mp_crypto_cfg_t tmp;
    if (nvs_get_blob(h, MP_NVS_KEY_CRYPTO, &tmp, &len) == ESP_OK && len == sizeof(tmp) && tmp.magic == MP_CRYPTO_MAGIC) {
        tmp.key_hex[sizeof(tmp.key_hex) - 1] = '\0';
        tmp.iv_hex[sizeof(tmp.iv_hex) - 1] = '\0';
        tmp.enable = tmp.enable ? 1 : 0;
        tmp.alg = (tmp.alg <= 1) ? tmp.alg : 0;
        tmp.mode = tmp.mode ? 1 : 0;
        s_crypto = tmp;
    }
    nvs_close(h);
}

static bool mp_crypto_save_nvs(const mp_crypto_cfg_t *cfg)
{
    nvs_handle_t h;
    if (nvs_open(MP_NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t r1 = nvs_set_blob(h, MP_NVS_KEY_CRYPTO, cfg, sizeof(*cfg));
    esp_err_t r2 = (r1 == ESP_OK) ? nvs_commit(h) : r1;
    nvs_close(h);
    return (r2 == ESP_OK);
}

/* ------------------------------- 字符串格式化小工具 ------------------------------- */
static void fmt_door_time(char out[32], const struct threshold_params *t)
{
    snprintf(out, 32, "%02u:%02u-%02u:%02u",
             (unsigned)(t->door_open_time / 60U), (unsigned)(t->door_open_time % 60U),
             (unsigned)(t->door_close_time / 60U), (unsigned)(t->door_close_time % 60U));
}

static bool parse_door_time(const char *s, uint16_t out_min[2])
{
    int a, b, c, d;
    char tail;
    if (sscanf(s, "%d:%d-%d:%d%c", &a, &b, &c, &d, &tail) != 4) return false;
    if (a < 0 || a > 23 || b < 0 || b > 59 || c < 0 || c > 23 || d < 0 || d > 59) return false;
    out_min[0] = (uint16_t)(a * 60 + b);
    out_min[1] = (uint16_t)(c * 60 + d);
    return true;
}

static bool parse_sync_time(const char *s, int out_t[6])
{
    int a[6] = {0};
    char tail;
    if (sscanf(s, "%d-%d-%d %d:%d:%d%c", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &tail) == 6 ||
        sscanf(s, "%d/%d/%d %d:%d:%d%c", &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &tail) == 6) {
        if (a[0] < 2024 || a[1] < 1 || a[1] > 12 || a[2] < 1 || a[2] > 31 ||
            a[3] < 0 || a[3] > 23 || a[4] < 0 || a[4] > 59 || a[5] < 0 || a[5] > 59) return false;
        for (int i = 0; i < 6; i++) out_t[i] = a[i];
        return true;
    }
    return false;
}

static uint8_t read_cam_brand(uint8_t idx)
{
    carema_t *cp = (carema_t *)app_get_carema_param_function();
    if (cp != NULL && idx < MP_CAM_NUM) return cp->brand[idx];
    return 0;
}

static uint8_t cam_brand_to_opt(uint8_t b)
{
    if (b == 0) return 0;           /* 海康 */
    if (b == 1) return 1;           /* 大华 */
    return 2;                       /* 其他（含宇视等） */
}

/* ------------------------------- 各页面 GET 数据构造（键名严格对齐单片机 model） ------------------------------- */
/* 返回 false 表示 btntype 不认识 */
static bool mp_build_page_data(const char *page, wjw_t *w)
{
    struct local_ip_t *loc = (struct local_ip_t *)app_get_local_network_function();
    struct remote_ip *rem = (struct remote_ip *)app_get_remote_network_function();
    snmp_oid_t *snmp = (snmp_oid_t *)app_get_snmp_oid_function();

    if (strcmp(page, "systemStatus") == 0) {
        uint32_t idw[3] = {0};
        start_get_device_id_hex(idw);
        wjw_kv_str(w, "no3", HARD_NO_STR);
        wjw_kv_str(w, "no2", SOFT_NO_STR);
        mp_kv_f(w, "no1", "%08lX%08lX%08lX", (unsigned long)idw[0], (unsigned long)idw[1], (unsigned long)idw[2]);
        return true;
    }

    if (strcmp(page, "VACollection") == 0) {
        /* 电气量由控制板采集：总 4 项 + 控制板 3 路支路；控制板无 4~8 路如实标不支持，无有效值显 "--" */
        char tmp[24];
        ctrl_board_status_t cb;
        bool cb_ok = ctrl_board_snapshot(&cb);
        static const char *const total_keys[4] = { "vol", "cur", "power", "elec" };
        double total_val[4] = { 0.0, 0.0, 0.0, 0.0 };
        bool total_valid[4] = { false, false, false, false };

        if (cb_ok) {
            total_val[0] = (double)cb.data.V;         total_valid[0] = (cb.valid.V != 0U);
            total_val[1] = (double)cb.data.A;         total_valid[1] = (cb.valid.A != 0U);
            total_val[2] = atof(cb.data.APOWER);      total_valid[2] = (cb.data.APOWER[0] != '\0');
            total_val[3] = atof(cb.data.AKW);         total_valid[3] = (cb.data.AKW[0] != '\0');
        }
        for (int t = 0; t < 4; t++) {
            if (total_valid[t]) {
                snprintf(tmp, sizeof(tmp), "%.2f", total_val[t]);
            } else {
                snprintf(tmp, sizeof(tmp), "--");
            }
            wjw_kv_str(w, total_keys[t], tmp);
        }
        for (int ch = 1; ch <= 8; ch++) {
            for (int t = 0; t < 4; t++) {
                char key[12];
                bool ok = false;
                double val = 0.0;

                snprintf(key, sizeof(key), "%s%d", (t == 0) ? "vol" : (t == 1) ? "cur" : (t == 2) ? "power" : "elec", ch);
                if (ch - 1 >= 3) {
                    wjw_kv_str(w, key, "不支持");
                    continue;
                }
                if (cb_ok) {
                    switch (t) {
                        case 0: ok = (cb.valid.CHV != 0U);   val = (double)cb.data.CHV[ch - 1];   break;
                        case 1: ok = (cb.valid.CHA != 0U);   val = (double)cb.data.CHA[ch - 1];   break;
                        case 2: ok = (cb.valid.POWER != 0U); val = (double)cb.data.POWER[ch - 1]; break;
                        default: ok = (cb.valid.ELEC != 0U); val = (double)cb.data.ELEC[ch - 1];  break;
                    }
                }
                if (ok) {
                    snprintf(tmp, sizeof(tmp), "%.2f", val);
                } else {
                    snprintf(tmp, sizeof(tmp), "--");
                }
                wjw_kv_str(w, key, tmp);
            }
        }
        return true;
    }

    if (strcmp(page, "switchStatus") == 0) {
        /* 直读控制板三路继电器镜像：RELAY 1=吸合(开) 2=断开(关)；控制板仅 3 路，第 4~8 路恒 0 */
        ctrl_board_status_t cb;
        bool cb_ok = ctrl_board_snapshot(&cb) && cb.valid.RELAY;

        for (int i = 0; i < MP_RELAY_UI_NUM; i++) {
            char key[8];
            int on = (cb_ok && i < 3 && cb.data.RELAY[i] == 1) ? 1 : 0;
            snprintf(key, sizeof(key), "sw%d", i + 1);
            wjw_kv_int(w, key, on);
        }
        return true;
    }

    if (strcmp(page, "sensorCollection") == 0) {
        char tmp[32];
        ctrl_board_status_t cb;
        bool cb_ok = ctrl_board_snapshot(&cb);
        /* 采集板源码口径 DS（com.c: key_s[DOOR_KEY] ? 1 : 2，PA9 高=开门）：1=开 / 2=关 */
        const char *door_txt = "--";
        if (cb_ok && cb.valid.DS) {
            door_txt = (cb.data.DS == 1) ? "开启" : (cb.data.DS == 2) ? "关闭" : "--";
        }

        if (cb_ok && cb.valid.T) { snprintf(tmp, sizeof(tmp), "%.2f℃", (double)cb.data.T); }
        else                     { snprintf(tmp, sizeof(tmp), "--"); }
        wjw_kv_str(w, "temp", tmp);

        if (cb_ok && cb.valid.H) { snprintf(tmp, sizeof(tmp), "%.1f%%", (double)cb.data.H); }
        else                     { snprintf(tmp, sizeof(tmp), "--"); }
        wjw_kv_str(w, "humi", tmp);

        if (cb_ok && cb.valid.P) { mp_kv_f(w, "pose", "%ld", (long)cb.data.P); }
        else                     { wjw_kv_str(w, "pose", "--"); }
        wjw_kv_str(w, "door", door_txt);
        wjw_kv_str(w, "spd", (cb_ok && cb.valid.SPD) ? (cb.data.SPD == 2 ? "故障/动作" : "正常") :
                            ((cb_ok && cb.valid.ERR) ? (strstr(cb.data.ERR, "30700000") ? "故障/动作" : "正常") : "--"));
        /* 采集板 WATER 由 0xC2 事件上报（1=水浸/0=正常）；未收到过事件不冒称“正常” */
        if (cb_ok && cb.valid.WATER) { wjw_kv_str(w, "water", cb.data.WATER != 0 ? "水浸告警" : "正常"); }
        else                         { wjw_kv_str(w, "water", "--"); }
        if (cb_ok && cb.valid.MIU) { mp_kv_f(w, "ld", "%ld mA", (long)cb.data.MIU); }
        else                       { wjw_kv_str(w, "ld", "--"); }
#if (configUSE_DC_IN == 1)
        wjw_kv_str(w, "dcin", "--");    /* 控制板 0xE1 不上报直流电压，本机直流采集已移除，不伪造 0.00 */
#else
        wjw_kv_str(w, "dcin", "不支持"); /* 与参考 ssi_unsupport 一致 */
#endif
        wjw_kv_str(w, "elock", elock_is_locked() ? "已锁定" : "已开锁");
        return true;
    }

    if (strcmp(page, "controllerData") == 0) {
        /* 与单片机参考固件一致：本机未接太阳能控制器，25 项全部返回“不支持” */
        static const char *const ck[25] = {
            "m_comm", "m_upd", "m_soc", "m_bv", "m_ba", "m_bp", "m_lv", "m_la", "m_lp",
            "m_sv", "m_sa", "m_sp", "m_dc", "m_tc", "m_dd", "m_td", "m_at", "m_dt",
            "m_rd", "m_dn", "m_cs", "m_bs", "m_ht", "m_od", "m_fc"
        };
        for (int i = 0; i < 25; i++) wjw_kv_str(w, ck[i], "不支持");
        return true;
    }

    if (strcmp(page, "ThresholdData") == 0) {
        const struct threshold_params *t = (const struct threshold_params *)app_get_threshold_param_function();
        char dt[32];
        fmt_door_time(dt, t);
        mp_kv_f(w, "aa", "%u", (unsigned)t->volt_max);
        mp_kv_f(w, "ab", "%u", (unsigned)t->volt_min);
        mp_kv_f(w, "ac", "%u", (unsigned)t->current);
        mp_kv_f(w, "ad", "%u", (unsigned)t->angle);
        mp_kv_f(w, "ae", "%d", (int)t->temp_high);
        mp_kv_f(w, "af", "%d", (int)t->temp_low);
        mp_kv_f(w, "ag", "%d", (int)t->humi_high);
        mp_kv_f(w, "ah", "%d", (int)t->humi_low);
        wjw_kv_str(w, "ak", dt);
        mp_kv_f(w, "am", "%u", (unsigned)t->miu);
        mp_kv_f(w, "bc", "%u", (unsigned)t->net_reload);
        mp_kv_f(w, "bd", "%u", (unsigned)t->net_retime);
        mp_kv_f(w, "N", "%u", (unsigned)t->net_delay_time);
        mp_kv_f(w, "bi", "%u", (unsigned)t->dc_volt_max);
        mp_kv_f(w, "bj", "%u", (unsigned)t->dc_volt_min);
        mp_kv_f(w, "bk", "%u", (unsigned)t->dc_volt_off);
        return true;
    }

    if (strcmp(page, "BeidouData") == 0) {
        GPS_Data gd;
        memset(&gd, 0, sizeof(gd));
        gps_get_data(&gd);
        char dbuf[40];
        mp_kv_f(w, "bd_num", "%u", (unsigned)gd.satellites);
        snprintf(dbuf, sizeof(dbuf), "%.1f (HDOP)", gd.hdop);
        wjw_kv_str(w, "bd_signal", dbuf);
        wjw_kv_str(w, "bd_status", gd.valid ? "已定位" : "未定位");
        snprintf(dbuf, sizeof(dbuf), "%.6f", gd.longitude);
        wjw_kv_str(w, "bd_lon", dbuf);
        snprintf(dbuf, sizeof(dbuf), "%.6f", gd.latitude);
        wjw_kv_str(w, "bd_lat", dbuf);
        if (!gd.valid) {
            wjw_kv_str(w, "bd_dir", "--");
        } else {
            snprintf(dbuf, sizeof(dbuf), "%s经·%s纬", (gd.longitude >= 0) ? "东" : "西", (gd.latitude >= 0) ? "北" : "南");
            wjw_kv_str(w, "bd_dir", dbuf);
        }
        return true;
    }

    if (strcmp(page, "systemSetting") == 0) {
        char tstr[32], cbuf[64];
        app_get_current_time(tstr);
        struct device_param *dp = (struct device_param *)app_get_device_param_function();
        app_get_network_connect_status(cbuf);
        uint8_t tran = 2;
        if (loc != NULL) {
            if (loc->server_mode == SERVER_MODE_LWIP) tran = 0;
            else if (loc->server_mode == SERVER_MODE_GPRS) tran = 1;
            else tran = 2;
        }
        wjw_kv_str(w, "a", tstr);
        mp_kv_f(w, "b", "%lX", dp ? (unsigned long)dp->id.i : 0UL);   /* 十六进制 ID，与参考 %X 一致 */
        wjw_kv_str(w, "c", dp ? (const char *)dp->name : "");
        wjw_kv_str(w, "d", "******");
        wjw_kv_str(w, "C", cbuf);
        wjw_kv_int(w, "tran", (int64_t)tran);
        wjw_kv_uint(w, "J", (uint64_t)(app_get_report_time() / 1000U));
        return true;
    }

    if (strcmp(page, "gprsSetting") == 0) {
        char b1[32] = {0}, b2[64] = {0}, addr[96] = "--";
        gsm_flow_snapshot_t snap;
        gsm_flow_get_snapshot(&snap);
        gsm_gst_run_status_function(b1, 0);
        gsm_gst_run_status_function(b2, 1);
        if (snap.server_addr[0] != '\0') {
            mp_safe_str(addr, sizeof(addr), snap.server_addr);
        } else if (rem != NULL && rem->outside_iporname[0] != 0) {
            snprintf(addr, sizeof(addr), "%s:%lu", (const char *)rem->outside_iporname, (unsigned long)rem->outside_port);
        }

        /* 4G 数据面为 USB RNDIS 网卡（USB FS OTG1），AT 控制仍在 UART4 */
        wjw_kv_str(w, "mode", "USB RNDIS (UART AT)");
        wjw_kv_str(w, "usb_link", ml353_rndis_is_link_up() ? "已连接" : "未连接");
        wjw_kv_str(w, "usb_speed", "USB FS 12Mbps");
        char mac_str[32] = "--";
        ml353_rndis_get_mac_str(mac_str, sizeof(mac_str));
        wjw_kv_str(w, "ecm_mac", mac_str);
        char gw_str[20] = "--";
        esp_netif_t *rn_netif = ml353_rndis_get_netif();
        if (rn_netif != NULL) {
            esp_netif_ip_info_t ip_info;
            if (esp_netif_get_ip_info(rn_netif, &ip_info) == ESP_OK && !ip4_addr_isany(&ip_info.gw)) {
                snprintf(gw_str, sizeof(gw_str), "%s", ip4addr_ntoa((const ip4_addr_t *)&ip_info.gw));
            }
        }
        wjw_kv_str(w, "ecm_gw", gw_str);
        wjw_kv_str(w, "sign", b1);
        wjw_kv_str(w, "gprs", b2);
        wjw_kv_str(w, "ecm_ip", ml353_rndis_is_up() ? ml353_rndis_get_ip() : "--");
        wjw_kv_str(w, "server", snap.tcp_state == 1 ? "已连接平台" : "未连接");
        wjw_kv_str(w, "server_addr", addr);
        wjw_kv_str(w, "iccid", snap.ccid[0] ? snap.ccid : (const char *)gsm_get_sim_ccid_function());
        wjw_kv_str(w, "model", snap.model[0] ? snap.model : "ML353");
        wjw_kv_str(w, "imei", snap.imei[0] ? snap.imei : (const char *)gprs_get_imei_function());
        return true;
    }

    if (strcmp(page, "networkSetting") == 0) {
        char s[24];
        snprintf(s, sizeof(s), "%u.%u.%u.%u", loc->ip[0], loc->ip[1], loc->ip[2], loc->ip[3]);
        wjw_kv_str(w, "e", s);
        snprintf(s, sizeof(s), "%u.%u.%u.%u", loc->netmask[0], loc->netmask[1], loc->netmask[2], loc->netmask[3]);
        wjw_kv_str(w, "f", s);
        snprintf(s, sizeof(s), "%u.%u.%u.%u", loc->gateway[0], loc->gateway[1], loc->gateway[2], loc->gateway[3]);
        wjw_kv_str(w, "g", s);
        snprintf(s, sizeof(s), "%u.%u.%u.%u", loc->dns[0], loc->dns[1], loc->dns[2], loc->dns[3]);
        wjw_kv_str(w, "h", s);
        snprintf(s, sizeof(s), "%02x-%02x-%02x-%02x-%02x-%02x", loc->mac[0], loc->mac[1], loc->mac[2], loc->mac[3], loc->mac[4], loc->mac[5]);
        wjw_kv_str(w, "L", s);
        snprintf(s, sizeof(s), "%u.%u.%u.%u", loc->ping_ip[0], loc->ping_ip[1], loc->ping_ip[2], loc->ping_ip[3]);
        wjw_kv_str(w, "i", s);
        snprintf(s, sizeof(s), "%u.%u.%u.%u", loc->ping_sub_ip[0], loc->ping_sub_ip[1], loc->ping_sub_ip[2], loc->ping_sub_ip[3]);
        wjw_kv_str(w, "K", s);
        snprintf(s, sizeof(s), "%u.%u.%u.%u", loc->multicast_ip[0], loc->multicast_ip[1], loc->multicast_ip[2], loc->multicast_ip[3]);
        wjw_kv_str(w, "O", s);
        mp_kv_f(w, "P", "%lu", (unsigned long)loc->multicast_port);
        snprintf(s, sizeof(s), "%u.%u.%u.%u", snmp->switch_ip[0], snmp->switch_ip[1], snmp->switch_ip[2], snmp->switch_ip[3]);
        wjw_kv_str(w, "bf", s);
        return true;
    }

    if (strcmp(page, "caremaSetting") == 0) {
        const char ip_keys[6] = { 'm', 'n', 'o', 'p', 'q', 'r' };
        for (int i = 0; i < MP_CAM_NUM; i++) {
            char key[2] = { ip_keys[i], '\0' };
            uint8_t ip[4] = {0};
            app_get_camera_function(ip, (uint8_t)i);
            char ipstr[20];
            snprintf(ipstr, sizeof(ipstr), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
            wjw_kv_str(w, key, ipstr);
        }
        static const char *const bkeys[6] = { "a_b", "b_b", "c_b", "d_b", "e_b", "f_b" };
        for (int i = 0; i < MP_CAM_NUM; i++) {
            wjw_kv_int(w, bkeys[i], (int64_t)cam_brand_to_opt(read_cam_brand((uint8_t)i)));
        }
        uint8_t sm = app_get_carema_search_mode();   /* 存储值 1/2/3 → 下拉索引 0/1/2 */
        wjw_kv_int(w, "camera_tran", (int64_t)((sm >= 1 && sm <= 3) ? (sm - 1) : 0));
        wjw_kv_int(w, "onvif_running", onvif_udp_is_running() ? 1 : 0);
        return true;
    }

    if (strcmp(page, "carema_user") == 0) {
        for (int i = 0; i < MP_CAM_NUM; i++) {
            char name[24] = {0}, pwd[24] = {0}, k[6];
            carema_t *cp = (carema_t *)app_get_carema_param_function();
            if (cp != NULL) {
                mp_safe_str(name, sizeof(name), cp->name[i]);
                mp_safe_str(pwd, sizeof(pwd), cp->pwd[i]);
            }
            snprintf(k, sizeof(k), "a%d", i + 1); wjw_kv_str(w, k, name);
            snprintf(k, sizeof(k), "b%d", i + 1); wjw_kv_str(w, k, pwd);
            snprintf(k, sizeof(k), "c%d", i + 1);
            mp_kv_f(w, k, "%d", app_get_camera_port_function((uint8_t)i));
        }
        return true;
    }

    if (strcmp(page, "tunnelSetting") == 0) {
        tunnel_param_t *tp = app_get_tunnel_param_function();
        uint32_t blocked = 0, bytes = 0;
        uint8_t streams = 0;
        cam_tunnel_get_stat(&blocked, &bytes, &streams);
        const char *st = "未启用";
        switch (cam_tunnel_get_state()) {
            case CAM_TUNNEL_ST_WAIT_NET:   st = "等待4G网卡"; break;
            case CAM_TUNNEL_ST_CONNECTING: st = "连接中"; break;
            case CAM_TUNNEL_ST_CONNECTED:  st = "已连接"; break;
            case CAM_TUNNEL_ST_AUTH_FAIL:  st = "令牌错误"; break;
            case CAM_TUNNEL_ST_RETRY:      st = "重试中"; break;
            default:                       st = "未启用"; break;
        }
        char st_full[128];
        uint8_t tgt = (tp->mode <= CAM_TUNNEL_CAM_MAX) ? tp->mode : 0;
        if (tp->enable != 0 && tgt != 0 && cam_tunnel_get_cam_state((uint8_t)(tgt - 1)) == CAM_TUNNEL_CAM_FAIL) {
            snprintf(st_full, sizeof(st_full), "%s，摄像机IP不通", st);
        } else {
            snprintf(st_full, sizeof(st_full), "%s", st);
        }
        wjw_kv_int(w, "tun_en", tp->enable ? 1 : 0);
        wjw_kv_str(w, "tun_host", tp->host);
        wjw_kv_uint(w, "tun_port", tp->port);
        wjw_kv_str(w, "tun_token", tp->token);
        wjw_kv_int(w, "tun_target", tgt);
        wjw_kv_str(w, "tun_state", st_full);
        wjw_kv_uint(w, "tun_blk", blocked);
        wjw_kv_uint(w, "tun_streams", streams);
        wjw_kv_uint(w, "tun_bytes", bytes);
        return true;
    }

    if (strcmp(page, "cameraPhoto") == 0) {
        wjw_kv_str(w, "photo_state", uvc_photo_get_state());
        wjw_kv_uint(w, "photo_size", uvc_photo_get_size());
        wjw_kv_str(w, "photo_path", uvc_photo_get_path()[0] ? uvc_photo_get_path() : "--");
        wjw_kv_int(w, "photo_ready", uvc_photo_is_camera_ready() ? 1 : 0);
        wjw_kv_int(w, "photo_busy", camera_photo_is_busy() ? 1 : 0);
        wjw_kv_str(w, "upload_state", camera_photo_get_upload_state());
        wjw_kv_int(w, "upload_ret", camera_photo_get_last_ret());
        return true;
    }

    if (strcmp(page, "cryptoSetting") == 0) {
        mp_crypto_load_once();
        wjw_kv_int(w, "crypto_en", s_crypto.enable);
        wjw_kv_int(w, "crypto_alg", s_crypto.alg);
        wjw_kv_int(w, "crypto_mode", s_crypto.mode);
        wjw_kv_str(w, "crypto_key", s_crypto.key_hex);
        wjw_kv_str(w, "crypto_iv", s_crypto.iv_hex);
        /* 本工程未挂载 SM4 加密芯片，芯片状态如实反馈离线；当前算法对齐参考 crypto_alg_name() */
        wjw_kv_str(w, "crypto_chip", "离线（未挂载SM4芯片）");
        wjw_kv_str(w, "crypto_cur", (s_crypto.alg == 1) ? "SM4" : "OFF");
        return true;
    }

    if (strcmp(page, "serverset") == 0) {
        struct remote_ip *pb = (struct remote_ip *)app_get_backups_function();
        wjw_kv_str(w, "D", rem ? (const char *)rem->inside_iporname : "");
        wjw_kv_uint(w, "E", rem ? rem->inside_port : 0);
        wjw_kv_str(w, "F", rem ? (const char *)rem->outside_iporname : "");
        wjw_kv_uint(w, "G", rem ? rem->outside_port : 0);
        wjw_kv_str(w, "ae", pb ? (const char *)pb->inside_iporname : "");
        wjw_kv_uint(w, "af", pb ? pb->inside_port : 0);
        wjw_kv_str(w, "ag", pb ? (const char *)pb->outside_iporname : "");
        wjw_kv_uint(w, "ah", pb ? pb->outside_port : 0);
        return true;
    }

    if (strcmp(page, "update_addr") == 0) {
        struct update_addr *u = (struct update_addr *)app_get_http_ota_function();
        struct upload_addr *up = (struct upload_addr *)app_get_http_upload_function();
        char s[24];
        snprintf(s, sizeof(s), "%u.%u.%u.%u", u->ip[0], u->ip[1], u->ip[2], u->ip[3]);
        wjw_kv_str(w, "ba", s);
        wjw_kv_uint(w, "bb", u->port);
        snprintf(s, sizeof(s), "%u.%u.%u.%u", up->ip[0], up->ip[1], up->ip[2], up->ip[3]);
        wjw_kv_str(w, "bg", s);
        wjw_kv_uint(w, "bh", up->port);
        return true;
    }

    if (strcmp(page, "sdStorage") == 0) {
        bool inserted = sdcard_is_inserted();
        if (inserted && !sdcard_is_mounted() && (uint32_t)((uint32_t)(esp_timer_get_time() / 1000) - s_sd_mount_retry_ms) > 10000U) {
            s_sd_mount_retry_ms = (uint32_t)(esp_timer_get_time() / 1000);
            (void)sdcard_init();
        }
        sdcard_card_info_t ci;
        bool mounted = sdcard_is_mounted() && (sdcard_get_card_info(&ci) == ESP_OK);
        /* 注意：ESP-IDF 的 statvfs() 是未实现桩（返回 -1 / ENOSYS），必须用 esp_vfs_fat_info 查询容量 */
        uint64_t total_bytes = 0, free_bytes = 0;
        bool vfs_ok = (mounted && esp_vfs_fat_info(SDCARD_MOUNT_POINT, &total_bytes, &free_bytes) == ESP_OK && total_bytes > 0);

        wjw_kv_str(w, "sd_cd", inserted ? "已插入" : "未插入");
        if (!inserted) wjw_kv_str(w, "sd_mnt", "未插入");
        else if (mounted) wjw_kv_str(w, "sd_mnt", "已挂载");
        else wjw_kv_str(w, "sd_mnt", "未挂载");

        if (mounted) {
            const char *ctype = ci.is_mmc ? "MMC" : (ci.capacity_bytes >= (4ULL * 1024ULL * 1024ULL * 1024ULL) ? "SDHC/SDXC" : "SDSC");
            wjw_kv_str(w, "sd_type", ctype);
            mp_kv_f(w, "sd_cap", "%llu MB", (unsigned long long)(ci.capacity_bytes / (1024ULL * 1024ULL)));
            mp_kv_f(w, "sd_rca", "0x%04X", (unsigned)ci.rca);
            mp_kv_f(w, "sd_cid", "MID%02X/PSN%08X", (unsigned)ci.mfg_id, (unsigned)ci.serial);
        } else {
            wjw_kv_str(w, "sd_type", "--");
            wjw_kv_str(w, "sd_cap", "--");
            wjw_kv_str(w, "sd_rca", "--");
            wjw_kv_str(w, "sd_cid", "--");
        }

        if (vfs_ok) {
            unsigned long long total_mb = (unsigned long long)(total_bytes / (1024ULL * 1024ULL));
            unsigned long long used_mb = (unsigned long long)((total_bytes - free_bytes) / (1024ULL * 1024ULL));
            unsigned long long free_mb = (unsigned long long)(free_bytes / (1024ULL * 1024ULL));
            wjw_kv_str(w, "sd_fs", "FATFS");
            wjw_kv_str(w, "sd_clu", "--");
            mp_kv_f(w, "sd_total", "%llu MB", total_mb);
            mp_kv_f(w, "sd_used", "%llu MB", used_mb);
            mp_kv_f(w, "sd_free", "%llu MB", free_mb);
            DIR *d = opendir(SDCARD_MOUNT_POINT);
            unsigned int cnt = 0;
            if (d != NULL) {
                struct dirent *ent;
                while ((ent = readdir(d)) != NULL) {
                    if (strcmp(ent->d_name, ".") != 0 && strcmp(ent->d_name, "..") != 0) cnt++;
                }
                closedir(d);
            }
            mp_kv_f(w, "sd_items", "%u", cnt);
        } else {
            wjw_kv_str(w, "sd_fs", mounted ? "无文件系统" : "未挂载");
            wjw_kv_str(w, "sd_clu", "--");
            wjw_kv_str(w, "sd_total", "--");
            wjw_kv_str(w, "sd_used", "--");
            wjw_kv_str(w, "sd_free", "--");
            wjw_kv_str(w, "sd_items", "0");
        }
        mp_kv_f(w, "sd_pin", "GPIO46 %s", inserted ? "LOW" : "HIGH");
        return true;
    }

    if (strcmp(page, "snmp_set") == 0) {
        for (int b = 0; b < 3; b++) {
            for (int j = 0; j < 7; j++) {
                char k[10];
                snprintf(k, sizeof(k), "s%d_%d", b, j);
                wjw_kv_str(w, k, snmp->ipc_oid[b][j]);
            }
        }
        for (int j = 0; j < 4; j++) {
            char k[10];
            snprintf(k, sizeof(k), "s3_%d", j);
            wjw_kv_str(w, k, snmp->onv_oid[0][j]);
        }
        for (int j = 0; j < 5; j++) {
            char k[10];
            snprintf(k, sizeof(k), "s4_%d", j);
            wjw_kv_str(w, k, snmp->switch_oid[0][j]);
        }
        return true;
    }

    if (strcmp(page, "snmp_test") == 0) {
        wjw_kv_int(w, "dev_type", app_get_snmp_dev_type_function());
        wjw_kv_int(w, "snmp_running", snmp_udp_is_running() ? 1 : 0);
        const char *st_txt = "空闲";
        switch (snmp_get_status()) {
            case SNMP_NONE:  st_txt = "空闲"; break;
            case SNMP_START: st_txt = "初始化"; break;
            case SNMP_LINK:  st_txt = "连接目标"; break;
            case SNMP_SEND:  st_txt = "发送请求"; break;
            case SNMP_RECV:  st_txt = "接收应答"; break;
            case SNMP_END:   st_txt = "结束"; break;
            default:         st_txt = "未知"; break;
        }
        wjw_kv_str(w, "snmp_state_text", st_txt);
        uint8_t brand = snmp_get_snmp_ipc_brand();
        if (brand >= 3) brand = 0;
        snmp_param_t *sp = snmp_get_snmp_param();
        for (int j = 0; j < 7; j++) {
            char k[10], clean[34];
            snprintf(k, sizeof(k), "res_%d", j);
            mp_safe_str(clean, sizeof(clean), (const char *)sp->ipc_param[brand][j]);
            wjw_kv_str(w, k, clean);
        }
        for (int j = 0; j < 4; j++) {
            char k[10], clean[34];
            snprintf(k, sizeof(k), "onv_%d", j);
            mp_safe_str(clean, sizeof(clean), (const char *)sp->onv_param[0][j]);
            wjw_kv_str(w, k, clean);
        }
        wjw_kv_str(w, "sw_brand", sp->switch_param[0].brand);
        wjw_kv_str(w, "sw_model", sp->switch_param[0].device_model);
        char ports[200] = {0};
        size_t off = 0;
        for (int p = 0; p < 10 && off + 14 < sizeof(ports); p++) {
            off += (size_t)snprintf(ports + off, sizeof(ports) - off, "%u%s", (unsigned)sp->switch_param[0].port_status[p], (p < 9) ? "," : "");
        }
        wjw_kv_str(w, "sw_ports", ports);
        wjw_kv_uint(w, "sw_brand_id", brand);
        return true;
    }

    if (strcmp(page, "system") == 0) {
        wjw_kv_uint(w, "sys_update_mode", update_get_mode_function());
        wjw_kv_uint(w, "sys_upload_mode", upload_get_mode_function());
        wjw_kv_str(w, "sys_elock", elock_is_locked() ? "已锁定" : "已开锁");
        wjw_kv_str(w, "sys_eth_tcp", eth_get_tcp_status() == 2 ? "已连接" : "未连接");
        return true;
    }

    return false;
}

/* ------------------------------- POST 保存与动作处理 ------------------------------- */
/* 保存失败时统一返回 false，并通过 err 写中文原因 */
static bool save_thresholds(const mp_req_t *r, char *err, size_t err_cap)
{
    struct threshold_params t = *(struct threshold_params *)app_get_threshold_param_function();
    struct { const char *k; long min; long max; long cur; } nums[] = {
        { "aa", 0, 65535, t.volt_max }, { "ab", 0, 65535, t.volt_min }, { "ac", 0, 65535, t.current },
        { "ad", 0, 255, t.angle }, { "ae", -40, 125, t.temp_high }, { "af", -40, 125, t.temp_low },
        { "ag", 0, 100, t.humi_high }, { "ah", 0, 100, t.humi_low }, { "am", 0, 65535, t.miu },
        { "bc", 0, 255, t.net_reload }, { "bd", 0, 255, t.net_retime }, { "N", 0, 255, t.net_delay_time },
        { "bi", 0, 65535, t.dc_volt_max }, { "bj", 0, 65535, t.dc_volt_min }, { "bk", 0, 65535, t.dc_volt_off }
    };
    for (size_t i = 0; i < sizeof(nums) / sizeof(nums[0]); i++) {
        if (!mp_has_key(r->body, r->toks, nums[i].k)) continue;
        long v = 0;
        if (!mp_int_val(r->body, r->toks, nums[i].k, nums[i].min, nums[i].max, &v)) {
            snprintf(err, err_cap, "阈值字段 %s 数值超出范围 [%ld, %ld]", nums[i].k, nums[i].min, nums[i].max);
            return false;
        }
        nums[i].cur = v;
    }
    t.volt_max = (uint16_t)nums[0].cur; t.volt_min = (uint16_t)nums[1].cur; t.current = (uint16_t)nums[2].cur;
    t.angle = (uint8_t)nums[3].cur; t.temp_high = (int8_t)nums[4].cur; t.temp_low = (int8_t)nums[5].cur;
    t.humi_high = (int8_t)nums[6].cur; t.humi_low = (int8_t)nums[7].cur; t.miu = (uint16_t)nums[8].cur;
    t.net_reload = (uint8_t)nums[9].cur; t.net_retime = (uint8_t)nums[10].cur; t.net_delay_time = (uint8_t)nums[11].cur;
    t.dc_volt_max = (uint16_t)nums[12].cur; t.dc_volt_min = (uint16_t)nums[13].cur; t.dc_volt_off = (uint16_t)nums[14].cur;

    if (mp_has_key(r->body, r->toks, "ak")) {
        char ds[32];
        uint16_t mins[2];
        if (!mp_val_str(r->body, r->toks, "ak", ds, sizeof(ds)) || !parse_door_time(ds, mins)) {
            snprintf(err, err_cap, "箱门时间格式须为 HH:MM-HH:MM（如 08:00-20:00）");
            return false;
        }
        app_set_door_time_function(mins);
    }

    /* 注意：app_set_threshold_param_function 漏拷 dc_volt_max/min/off 与 door_* 字段，
     * 先把完整结构写进运行参数指针，再统一触发 SAVE_FLAG_THRESHOLD 落盘 */
    struct threshold_params *dst = (struct threshold_params *)app_get_threshold_param_function();
    *dst = t;
    app_set_save_infor_function(SAVE_FLAG_THRESHOLD);
    return true;
}

static bool save_system_setting(const mp_req_t *r, char *err, size_t err_cap)
{
    struct device_param dp = *(struct device_param *)app_get_device_param_function();
    bool need_dev_save = false;

    if (mp_has_key(r->body, r->toks, "b")) {
        char bs[24] = {0};
        if (!mp_val_str(r->body, r->toks, "b", bs, sizeof(bs))) { snprintf(err, err_cap, "本机ID格式错误"); return false; }
        char *end = NULL;
        unsigned long idv = (bs[0] == '\0') ? 0UL : strtoul(bs, &end, 16);   /* 空数值按 0；非空与单片机 %X 一致按十六进制解析 */
        if (bs[0] != '\0' && (end == bs || *end != '\0')) { snprintf(err, err_cap, "本机ID须为十六进制数（如 1A2B）"); return false; }
        dp.id.i = (uint32_t)idv;
        need_dev_save = true;
    }
    if (mp_has_key(r->body, r->toks, "c")) {
        char nm[64] = {0};
        if (!mp_val_str(r->body, r->toks, "c", nm, sizeof(nm)) || strlen(nm) >= sizeof(dp.name)) {
            snprintf(err, err_cap, "设备名称长度须小于 52 字节");
            return false;
        }
        memset(dp.name, 0, sizeof(dp.name));
        snprintf((char *)dp.name, sizeof(dp.name), "%.*s", (int)sizeof(dp.name) - 1, nm);
        need_dev_save = true;
    }
    if (mp_has_key(r->body, r->toks, "d")) {
        char pw[32] = {0};
        if (!mp_val_str(r->body, r->toks, "d", pw, sizeof(pw))) { snprintf(err, err_cap, "密码读取失败"); return false; }
        if (strcmp(pw, "******") != 0 && pw[0] != '\0') {
            size_t n = strlen(pw);
            if (!web_api_password_strength_ok(pw)) {
                snprintf(err, err_cap, "密码格式错误：长度须为8~12位，由数字+大写英文字母+小写英文字母组成");
                return false;
            }
            memset(dp.password, 0, sizeof(dp.password));
            memcpy(dp.password, pw, n);
            dp.default_password = 0;
            need_dev_save = true;
        }
    }
    if (need_dev_save) {
        app_set_device_param_function(dp);
    }
    if (mp_has_key(r->body, r->toks, "J")) {
        long sec = 0;
        if (!mp_int_val(r->body, r->toks, "J", 1, 86400, &sec)) { snprintf(err, err_cap, "上报间隔时间须为 1~86400 秒整数"); return false; }
        app_set_report_time_function((uint32_t)sec);
    }
    if (mp_has_key(r->body, r->toks, "tran")) {
        long mode = 0;
        if (!mp_int_val(r->body, r->toks, "tran", 0, 2, &mode)) { snprintf(err, err_cap, "传输方式取值无效"); return false; }
        int8_t changed = app_set_transfer_mode_function((uint8_t)mode);
        if (changed) {
            eth_set_tcp_connect_reset();
            gsm_set_module_reset_function();
        }
    }
    if (mp_has_key(r->body, r->toks, "a")) {
        char ts[40] = {0};
        int t[6];
        if (mp_val_str(r->body, r->toks, "a", ts, sizeof(ts)) && ts[0] != '\0') {
            if (!parse_sync_time(ts, t)) { snprintf(err, err_cap, "同步时间格式须为 YYYY-MM-DD HH:MM:SS"); return false; }
            app_set_current_time(t, 0);
        }
    }
    return true;
}

static bool save_local_network(const mp_req_t *r, char *err, size_t err_cap)
{
    struct local_ip_t p = *(struct local_ip_t *)app_get_local_network_function();
    const struct { const char *k; uint8_t *dst; } ips[] = {
        { "e", p.ip }, { "f", p.netmask }, { "g", p.gateway }, { "h", p.dns },
        { "i", p.ping_ip }, { "K", p.ping_sub_ip }, { "O", p.multicast_ip }
    };
    for (size_t i = 0; i < sizeof(ips) / sizeof(ips[0]); i++) {
        if (!mp_has_key(r->body, r->toks, ips[i].k)) continue;
        char s[24] = {0};
        if (!mp_val_str(r->body, r->toks, ips[i].k, s, sizeof(s))) {
            snprintf(err, err_cap, "字段 %s 的 IPv4 地址格式不正确", ips[i].k);
            return false;
        }
        if (s[0] == '\0') { memset(ips[i].dst, 0, 4); continue; }   /* 空 IP 按 0.0.0.0 处理 */
        if (!mp_ipv4(s, ips[i].dst)) {
            snprintf(err, err_cap, "字段 %s 的 IPv4 地址格式不正确", ips[i].k);
            return false;
        }
    }
    if (mp_has_key(r->body, r->toks, "L")) {
        char ms[24];
        if (!mp_val_str(r->body, r->toks, "L", ms, sizeof(ms)) || !mp_mac(ms, p.mac)) {
            snprintf(err, err_cap, "MAC 地址格式不正确（支持 aa:bb:cc:dd:ee:ff 或 aa-bb-cc-dd-ee-ff）");
            return false;
        }
    }
    if (mp_has_key(r->body, r->toks, "P")) {
        long port = 0;
        if (!mp_int_val(r->body, r->toks, "P", 1, 65535, &port)) { snprintf(err, err_cap, "组播端口须为 1~65535"); return false; }
        p.multicast_port = (uint32_t)port;
    }
    if (mp_has_key(r->body, r->toks, "bf")) {
        char bs[24] = {0}; uint8_t bip[4] = {0};
        if (!mp_val_str(r->body, r->toks, "bf", bs, sizeof(bs)) || (bs[0] != '\0' && !mp_ipv4(bs, bip))) {
            snprintf(err, err_cap, "交换机IP格式不正确");
            return false;
        }
        app_set_snmp_ip_function(bip);   /* bs 留空时 bip 全 0（0.0.0.0） */
    }
    app_set_local_network_function(p);
    return true;
}

static bool save_cameras_ip_brand(const mp_req_t *r, char *err, size_t err_cap)
{
    const char ip_keys[6] = { 'm', 'n', 'o', 'p', 'q', 'r' };
    static const char *const bkeys[6] = { "a_b", "b_b", "c_b", "d_b", "e_b", "f_b" };
    uint8_t new_ip[MP_CAM_NUM][4];
    uint8_t new_brand[MP_CAM_NUM];
    for (int i = 0; i < MP_CAM_NUM; i++) {
        char k[2] = { ip_keys[i], '\0' };
        uint8_t cur_ip[4] = {0};
        app_get_camera_function(cur_ip, (uint8_t)i);
        memcpy(new_ip[i], cur_ip, 4);
        if (mp_has_key(r->body, r->toks, k)) {
            char s[24];
            if (!mp_val_str(r->body, r->toks, k, s, sizeof(s)) || !mp_ipv4(s, new_ip[i])) {
                /* 允许空字符串表示清空该路配置 */
                if (s[0] == '\0') memset(new_ip[i], 0, 4);
                else { snprintf(err, err_cap, "摄像机%d IP 地址格式不正确", i + 1); return false; }
            }
        }
        new_brand[i] = read_cam_brand((uint8_t)i);
        if (mp_has_key(r->body, r->toks, bkeys[i])) {
            long bv = 0;
            if (!mp_int_val(r->body, r->toks, bkeys[i], 0, 4, &bv)) { snprintf(err, err_cap, "摄像机品牌选择无效"); return false; }
            /* 下拉：0海康 1大华 2其他（写 2=宇视兼容硬件枚举） */
            new_brand[i] = (uint8_t)bv;
        }
    }
    for (int i = 0; i < MP_CAM_NUM; i++) {
        app_set_camera_num_function(new_ip[i], (uint8_t)i);
        app_set_camera_num_brand_function(new_brand[i], (uint8_t)i);
    }
    if (mp_has_key(r->body, r->toks, "camera_tran")) {
        long mode = 0;
        if (!mp_int_val(r->body, r->toks, "camera_tran", 0, 2, &mode)) { snprintf(err, err_cap, "检测方式选择无效"); return false; }
        app_set_carema_search_mode_function((uint8_t)mode, 0);   /* config_mode=0(web)：内部存 mode+1 */
    }
    return true;
}

static bool save_camera_users(const mp_req_t *r, char *err, size_t err_cap)
{
    struct cam_user_item { char name[20]; char pwd[20]; long port; } items[MP_CAM_NUM];
    carema_t *cp = (carema_t *)app_get_carema_param_function();
    for (int i = 0; i < MP_CAM_NUM; i++) {
        mp_safe_str(items[i].name, sizeof(items[i].name), cp->name[i]);
        mp_safe_str(items[i].pwd, sizeof(items[i].pwd), cp->pwd[i]);
        items[i].port = app_get_camera_port_function((uint8_t)i);
        if (items[i].port < 1 || items[i].port > 65535) items[i].port = 80;

        char ka[5], kb[5], kc[5], tmp[40];
        snprintf(ka, sizeof(ka), "a%d", i + 1);
        snprintf(kb, sizeof(kb), "b%d", i + 1);
        snprintf(kc, sizeof(kc), "c%d", i + 1);
        if (mp_has_key(r->body, r->toks, ka)) {
            if (!mp_val_str(r->body, r->toks, ka, tmp, sizeof(tmp)) || strlen(tmp) >= sizeof(items[i].name)) {
                snprintf(err, err_cap, "摄像机%d账号长度超限（<20字符）", i + 1); return false;
            }
            mp_safe_str(items[i].name, sizeof(items[i].name), tmp);
        }
        if (mp_has_key(r->body, r->toks, kb)) {
            if (!mp_val_str(r->body, r->toks, kb, tmp, sizeof(tmp)) || strlen(tmp) >= sizeof(items[i].pwd)) {
                snprintf(err, err_cap, "摄像机%d密码长度超限（<20字符）", i + 1); return false;
            }
            mp_safe_str(items[i].pwd, sizeof(items[i].pwd), tmp);
        }
        if (mp_has_key(r->body, r->toks, kc)) {
            long pv = 0;
            if (!mp_int_val(r->body, r->toks, kc, 1, 65535, &pv)) { snprintf(err, err_cap, "摄像机%d端口须为 1~65535", i + 1); return false; }
            items[i].port = pv;
        }
    }
    for (int i = 0; i < MP_CAM_NUM; i++) {
        app_set_camera_login_function(items[i].name, items[i].pwd, (int)items[i].port, (uint8_t)i);
    }
    return true;
}

static bool save_tunnel(const mp_req_t *r, char *err, size_t err_cap)
{
    tunnel_param_t t = *app_get_tunnel_param_function();
    if (mp_has_key(r->body, r->toks, "tun_en")) {
        long v; if (!mp_int_val(r->body, r->toks, "tun_en", 0, 1, &v)) { snprintf(err, err_cap, "隧道使能取值无效"); return false; }
        t.enable = (uint8_t)v;
    }
    if (mp_has_key(r->body, r->toks, "tun_host")) {
        char s[40] = {0};
        if (!mp_val_str(r->body, r->toks, "tun_host", s, sizeof(s))) {
            snprintf(err, err_cap, "隧道服务器地址读取失败"); return false;
        }
        if (s[0] == '\0' && t.enable) {
            snprintf(err, err_cap, "隧道开启时服务器地址不能为空（关闭隧道时允许留空）"); return false;
        }
        if (s[0] != '\0' && !mp_host_ok(s, sizeof(t.host))) {
            snprintf(err, err_cap, "隧道服务器地址仅允许字母数字 . - _ 且长度小于 32"); return false;
        }
        snprintf(t.host, sizeof(t.host), "%.31s", s);
    }
    if (mp_has_key(r->body, r->toks, "tun_port")) {
        long p; if (!mp_int_val(r->body, r->toks, "tun_port", 1, 65535, &p)) { snprintf(err, err_cap, "隧道端口须为 1~65535"); return false; }
        t.port = (uint16_t)p;
    }
    if (mp_has_key(r->body, r->toks, "tun_token")) {
        char s[40] = {0};
        if (!mp_val_str(r->body, r->toks, "tun_token", s, sizeof(s))) {
            snprintf(err, err_cap, "隧道令牌读取失败"); return false;
        }
        if (s[0] == '\0' && t.enable) {
            snprintf(err, err_cap, "隧道开启时令牌不能为空（关闭隧道时允许留空）"); return false;
        }
        if (s[0] != '\0' && !mp_host_ok(s, sizeof(t.token))) {
            snprintf(err, err_cap, "隧道令牌仅允许字母数字 . - _ 且长度小于 32"); return false;
        }
        snprintf(t.token, sizeof(t.token), "%.31s", s);
    }
    /* tun_target 为只读自动同步项（随 PC 助手通道在 link_open 中更新内存 mode），保存其它隧道参数时忽略它，
     * 也不因同步目标阻塞服务器地址等无关参数的保存；目标可达性在建流时由 tun_target_get 判定。 */
    app_set_tunnel_param_function(t);
    return true;
}

static bool save_crypto(const mp_req_t *r, char *err, size_t err_cap)
{
    mp_crypto_load_once();
    mp_crypto_cfg_t c = s_crypto;
    if (mp_has_key(r->body, r->toks, "crypto_en")) {
        long v; if (!mp_int_val(r->body, r->toks, "crypto_en", 0, 1, &v)) { snprintf(err, err_cap, "加密使能取值无效"); return false; }
        c.enable = (uint8_t)v;
    }
    if (mp_has_key(r->body, r->toks, "crypto_alg")) {
        long v; if (!mp_int_val(r->body, r->toks, "crypto_alg", 0, 1, &v)) { snprintf(err, err_cap, "加密算法取值无效"); return false; }
        c.alg = (uint8_t)v;
    }
    if (mp_has_key(r->body, r->toks, "crypto_mode")) {
        long v; if (!mp_int_val(r->body, r->toks, "crypto_mode", 0, 1, &v)) { snprintf(err, err_cap, "加密模式取值无效"); return false; }
        c.mode = (uint8_t)v;
    }
    if (mp_has_key(r->body, r->toks, "crypto_key")) {
        if (!mp_val_str(r->body, r->toks, "crypto_key", c.key_hex, sizeof(c.key_hex)) || !mp_hex_ok(c.key_hex, 32)) {
            snprintf(err, err_cap, "SM4密钥须为不超过 32 位的偶数位十六进制字符"); return false;
        }
    }
    if (mp_has_key(r->body, r->toks, "crypto_iv")) {
        if (!mp_val_str(r->body, r->toks, "crypto_iv", c.iv_hex, sizeof(c.iv_hex)) || !mp_hex_ok(c.iv_hex, 32)) {
            snprintf(err, err_cap, "CBC初始向量须为不超过 32 位的偶数位十六进制字符"); return false;
        }
    }
    if (c.enable && c.alg == 1 && strlen(c.key_hex) != 32) {
        snprintf(err, err_cap, "启用 SM4 加密时，密钥须为完整 32 位十六进制（16 字节）"); return false;
    }
    c.magic = MP_CRYPTO_MAGIC;
    if (!mp_crypto_save_nvs(&c)) {
        snprintf(err, err_cap, "加密参数写入 NVS 失败"); return false;
    }
    s_crypto = c;
    return true;
}

static bool save_remote(const mp_req_t *r, char *err, size_t err_cap)
{
    struct remote_ip rm = *(struct remote_ip *)app_get_remote_network_function();
    if (mp_has_key(r->body, r->toks, "D")) {
        char s[64] = {0};
        if (!mp_val_str(r->body, r->toks, "D", s, sizeof(s)) ||
            (s[0] != '\0' && !mp_host_ok(s, sizeof(rm.inside_iporname)))) {
            snprintf(err, err_cap, "内网1地址格式不正确（可留空；非空须为 IP 或域名，仅含字母数字 . - _）"); return false;
        }
        memset(rm.inside_iporname, 0, sizeof(rm.inside_iporname));
        snprintf((char *)rm.inside_iporname, sizeof(rm.inside_iporname), "%s", s);
    }
    if (mp_has_key(r->body, r->toks, "E")) {
        long p; if (!mp_int_val(r->body, r->toks, "E", 1, 65535, &p)) { snprintf(err, err_cap, "内网1端口须为 1~65535"); return false; }
        rm.inside_port = (uint32_t)p;
    }
    if (mp_has_key(r->body, r->toks, "F")) {
        char s[64] = {0};
        if (!mp_val_str(r->body, r->toks, "F", s, sizeof(s)) ||
            (s[0] != '\0' && !mp_host_ok(s, sizeof(rm.outside_iporname)))) {
            snprintf(err, err_cap, "外网1地址格式不正确（可留空；非空须为 IP 或域名，仅含字母数字 . - _）"); return false;
        }
        memset(rm.outside_iporname, 0, sizeof(rm.outside_iporname));
        snprintf((char *)rm.outside_iporname, sizeof(rm.outside_iporname), "%s", s);
    }
    if (mp_has_key(r->body, r->toks, "G")) {
        long p; if (!mp_int_val(r->body, r->toks, "G", 1, 65535, &p)) { snprintf(err, err_cap, "外网1端口须为 1~65535"); return false; }
        rm.outside_port = (uint32_t)p;
    }
    app_set_remote_network_function(rm);
    return true;
}

static bool save_update_addr(const mp_req_t *r, char *err, size_t err_cap)
{
    struct update_addr u = *(struct update_addr *)app_get_http_ota_function();
    struct upload_addr up = *(struct upload_addr *)app_get_http_upload_function();
    if (mp_has_key(r->body, r->toks, "ba")) {
        char s[24] = {0};
        if (!mp_val_str(r->body, r->toks, "ba", s, sizeof(s)) || (s[0] != '\0' && !mp_ipv4(s, u.ip))) {
            snprintf(err, err_cap, "升级url格式不正确（可留空，非空须为有效 IPv4 地址）"); return false;
        }
        if (s[0] == '\0') memset(u.ip, 0, 4);   /* 空地址按 0.0.0.0 处理 */
    }
    if (mp_has_key(r->body, r->toks, "bb")) {
        long p; if (!mp_int_val(r->body, r->toks, "bb", 1, 65535, &p)) { snprintf(err, err_cap, "升级端口须为 1~65535"); return false; }
        u.port = (uint32_t)p;
    }
    if (mp_has_key(r->body, r->toks, "bg")) {
        char s[24] = {0};
        if (!mp_val_str(r->body, r->toks, "bg", s, sizeof(s)) || (s[0] != '\0' && !mp_ipv4(s, up.ip))) {
            snprintf(err, err_cap, "上传url格式不正确（可留空，非空须为有效 IPv4 地址）"); return false;
        }
        if (s[0] == '\0') memset(up.ip, 0, 4);  /* 空地址按 0.0.0.0 处理 */
    }
    if (mp_has_key(r->body, r->toks, "bh")) {
        long p; if (!mp_int_val(r->body, r->toks, "bh", 1, 65535, &p)) { snprintf(err, err_cap, "上传端口须为 1~65535"); return false; }
        up.port = (uint32_t)p;
    }
    app_set_http_ota_function(u);
    app_set_http_upload_function(up);
    return true;
}

static bool save_snmp_oids(const mp_req_t *r, char *err, size_t err_cap)
{
    snmp_oid_t tmp = *(snmp_oid_t *)app_get_snmp_oid_function();
    for (int b = 0; b < 3; b++) {
        for (int j = 0; j < 7; j++) {
            char k[10], s[40]; uint8_t ber[40] = {0};
            snprintf(k, sizeof(k), "s%d_%d", b, j);
            if (!mp_has_key(r->body, r->toks, k)) continue;
            if (!mp_val_str(r->body, r->toks, k, s, sizeof(s))) { snprintf(err, err_cap, "OID 字段 %s 内容过长", k); return false; }
            if (s[0] == '\0') { memset(tmp.ipc_oid[b][j], 0, 40); tmp.ipc_ber_len[b][j] = 0; continue; }
            int n = snmp_oid_str_to_ber(s, ber, 40);
            if (n <= 0 || n > 40) { snprintf(err, err_cap, "OID %s 不是合法数字点分格式", s); return false; }
            memset(tmp.ipc_oid[b][j], 0, 40);
            snprintf(tmp.ipc_oid[b][j], 40, "%.*s", 39, s);
            memcpy(tmp.ipc_oid_ber[b][j], ber, (size_t)n);
            tmp.ipc_ber_len[b][j] = (uint8_t)n;
        }
    }
    for (int j = 0; j < 4; j++) {
        char k[10], s[40]; uint8_t ber[40] = {0};
        snprintf(k, sizeof(k), "s3_%d", j);
        if (!mp_has_key(r->body, r->toks, k)) continue;
        if (!mp_val_str(r->body, r->toks, k, s, sizeof(s))) { snprintf(err, err_cap, "OID 字段 %s 内容过长", k); return false; }
        if (s[0] == '\0') { memset(tmp.onv_oid[0][j], 0, 40); tmp.onv_ber_len[0][j] = 0; continue; }
        int n = snmp_oid_str_to_ber(s, ber, 40);
        if (n <= 0 || n > 40) { snprintf(err, err_cap, "OID %s 不是合法数字点分格式", s); return false; }
        memset(tmp.onv_oid[0][j], 0, 40);
        snprintf(tmp.onv_oid[0][j], 40, "%.*s", 39, s);
        memcpy(tmp.onv_oid_ber[0][j], ber, (size_t)n);
        tmp.onv_ber_len[0][j] = (uint8_t)n;
    }
    for (int j = 0; j < 5; j++) {
        char k[10], s[40]; uint8_t ber[40] = {0};
        snprintf(k, sizeof(k), "s4_%d", j);
        if (!mp_has_key(r->body, r->toks, k)) continue;
        if (!mp_val_str(r->body, r->toks, k, s, sizeof(s))) { snprintf(err, err_cap, "OID 字段 %s 内容过长", k); return false; }
        if (s[0] == '\0') { memset(tmp.switch_oid[0][j], 0, 40); tmp.switch_ber_len[0][j] = 0; continue; }
        int n = snmp_oid_str_to_ber(s, ber, 40);
        if (n <= 0 || n > 40) { snprintf(err, err_cap, "OID %s 不是合法数字点分格式", s); return false; }
        memset(tmp.switch_oid[0][j], 0, 40);
        snprintf(tmp.switch_oid[0][j], 40, "%.*s", 39, s);
        memcpy(tmp.switch_oid_ber[0][j], ber, (size_t)n);
        tmp.switch_ber_len[0][j] = (uint8_t)n;
    }
    snmp_oid_t *dst = (snmp_oid_t *)app_get_snmp_oid_function();
    *dst = tmp;
    app_set_save_infor_function(SAVE_FLAG_SNMP_OID);
    return true;
}

static esp_err_t h_mcu_page(httpd_req_t *req)
{
    char qbuf[128] = {0}, page[40] = {0};
    if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) != ESP_OK ||
        httpd_query_key_value(qbuf, "p", page, sizeof(page)) != ESP_OK || page[0] == '\0') {
        return mp_send_err(req, "400 Bad Request", "缺少查询参数 p（页类型）");
    }

    char *buf = (char *)malloc(MP_PAGE_BUF_SIZE);
    if (buf == NULL) return mp_send_err(req, "500 Internal Server Error", "内存不足");
    wjw_t w;
    wjw_init(&w, buf, MP_PAGE_BUF_SIZE);
    wjw_obj_begin(&w);
    wjw_kv_bool(&w, "ok", true);
    wjw_kv_str(&w, "btntype", page);
    wjw_key(&w, "data");
    wjw_obj_begin(&w);
    bool ok = mp_build_page_data(page, &w);
    wjw_obj_end(&w);
    wjw_obj_end(&w);

    if (!ok) {
        free(buf);
        return mp_send_err(req, "404 Not Found", "未知的页面类型");
    }
    esp_err_t r = mp_send_wjw(req, &w);
    free(buf);
    return r;
}

static esp_err_t h_mcu_cmd(httpd_req_t *req)
{
    if (!web_api_require_auth(req)) return ESP_OK;

    mp_req_t r;
    if (!mp_req_load(req, &r)) return mp_send_err(req, "400 Bad Request", "请求体不是有效 JSON 或内容为空");

    char cmd[40] = {0};
    if (!mp_val_str(r.body, r.toks, "cmd", cmd, sizeof(cmd)) || cmd[0] == '\0') {
        mp_req_free(&r);
        return mp_send_err(req, "400 Bad Request", "缺少 cmd 字段");
    }

    char err[128] = {0};
    char msg_buf[192] = {0};
    bool ok = true;
    const char *msg = "保存成功";

    if (strcmp(cmd, "threshold_save") == 0) ok = save_thresholds(&r, err, sizeof(err));
    else if (strcmp(cmd, "set_save") == 0) ok = save_system_setting(&r, err, sizeof(err));
    else if (strcmp(cmd, "local_save") == 0) ok = save_local_network(&r, err, sizeof(err));
    else if (strcmp(cmd, "camera_save") == 0) ok = save_cameras_ip_brand(&r, err, sizeof(err));
    else if (strcmp(cmd, "caremapwd_save") == 0) ok = save_camera_users(&r, err, sizeof(err));
    else if (strcmp(cmd, "tunnel_save") == 0) ok = save_tunnel(&r, err, sizeof(err));
    else if (strcmp(cmd, "crypto_save") == 0) {
        ok = save_crypto(&r, err, sizeof(err));
        msg = "参数已保存到 Flash（注：当前板未挂载 SM4 芯片，加密功能不会实际启用）";
    }
    else if (strcmp(cmd, "remote_save") == 0) ok = save_remote(&r, err, sizeof(err));
    else if (strcmp(cmd, "update_save") == 0) ok = save_update_addr(&r, err, sizeof(err));
    else if (strcmp(cmd, "snmp_save") == 0) ok = save_snmp_oids(&r, err, sizeof(err));
    else if (strcmp(cmd, "snmp_send") == 0) {
        long dt = 0;
        if (!mp_int_val(r.body, r.toks, "dev_type", 0, 7, &dt)) {
            ok = false; snprintf(err, sizeof(err), "设备类型须为 0~7");
        } else {
            app_set_snmp_dev_type_function((uint8_t)dt);
            uint8_t started = snmp_start_request();
            msg = started ? "SNMP 查询已启动" : "SNMP 任务忙或上轮任务待回收，请 1 秒后重试";
        }
    }
    else if (strcmp(cmd, "photo_take") == 0) {
        /* 改为后台异步执行“抓拍->存SD->上传平台”，避免 httpd 任务同步等待网络上传导致请求超时 */
        int trig = camera_photo_trigger(CAMERA_PHOTO_SRC_WEB);
        mp_req_free(&r);
        if (trig == 1) {
            return mp_send_err(req, "400 Bad Request", "未检测到 USB 摄像头（请确认摄像头已接入 HS USB 口且 UVC 已启动）");
        }
        if (trig == -1) {
            return mp_send_err(req, "400 Bad Request", "正在抓拍或上传中，请稍候再试");
        }
#if (configUSE_PHOTO_UPLOAD == 1)
        return mp_send_msg(req, "已触发抓拍：照片将保存到 SD 卡并上传平台，请稍候刷新查看状态");
#else
        return mp_send_msg(req, "已触发抓拍：照片将保存到 SD 卡（图片上传宏 configUSE_PHOTO_UPLOAD=0，已关闭上传）");
#endif
    }
    else if (strcmp(cmd, "switch") == 0) {
        /* 开关状态页每路支持三种动作：开(act=1) / 关(act=2) / 重启(act=3)。
         * 请求字段 swN_act=1/2/3；兼容旧前端 swN_switch=1（等同重启 act=3）。
         * 对控制板 1~3 路下发 0xD1 status=1/0/2；指令真正入队才算成功。 */
        int req_cnt = 0;
        int ok_cnt = 0;
        int last_rc = 0;
        int last_ch = 0;
        int last_act = 0;
        for (int i = 1; i <= 3; i++) {
            char ka[16] = {0};
            char ks[16] = {0};
            long act = 0;
            long sw = 0;
            snprintf(ka, sizeof(ka), "sw%d_act", i);
            snprintf(ks, sizeof(ks), "sw%d_switch", i);
            bool has_act = mp_int_val(r.body, r.toks, ka, 1, 3, &act);
            bool has_sw = mp_int_val(r.body, r.toks, ks, 0, 1, &sw);
            if (!has_act && !(has_sw && sw == 1)) continue;
            if (!has_act) act = 3;
            req_cnt++;
            int rc = app_power_ctrl_function((uint8_t)i, (uint8_t)act);
            if (rc == 0) {
                ok_cnt++;
            } else {
                last_rc = rc;
                last_ch = i;
                last_act = (int)act;
            }
        }
        if (req_cnt == 0) {
            msg = "未选择可控制的继电器（仅第 1~3 路接在控制板，动作码 1=开/2=关/3=重启）";
        } else if (ok_cnt == req_cnt) {
            snprintf(msg_buf, sizeof(msg_buf), "已向控制板下发 0xD1 指令（%d 路），继电器状态以回读镜像为准", ok_cnt);
            msg = msg_buf;
        } else if (last_rc == -4) {
            mp_req_free(&r);
            return mp_send_err(req, "503 Service Unavailable", "控制板链路未连接，未执行继电器动作");
        } else if (last_rc == -3) {
            mp_req_free(&r);
            return mp_send_err(req, "409 Conflict", "上一笔继电器命令正在执行，请 2 秒后重试");
        } else {
            snprintf(msg_buf, sizeof(msg_buf), "继电器 %d 动作 %d 下发失败", last_ch, last_act);
            mp_req_free(&r);
            return mp_send_err(req, "500 Internal Server Error", msg_buf);
        }
    }
    else if (strcmp(cmd, "updatelwip") == 0) {
        esp_err_t ota_rc = update_start_server_ota(UPDATE_MODE_LWIP);
        if (ota_rc != ESP_OK) {
            ok = false;
            snprintf(err, sizeof(err), "有线升级启动失败：%s（确认网线已连接且不在升级中）", esp_err_to_name(ota_rc));
        } else {
            msg = "已触发有线网络系统升级，进度请查看下方 OTA 卡片";
        }
    }
    else if (strcmp(cmd, "updategprs") == 0) {
        esp_err_t ota_rc = update_start_server_ota(UPDATE_MODE_GPRS);
        if (ota_rc != ESP_OK) {
            ok = false;
            snprintf(err, sizeof(err), "4G 升级启动失败：%s（确认 4G 已联网且不在升级中）", esp_err_to_name(ota_rc));
        } else {
            msg = "已触发 4G 无线系统升级，进度请查看下方 OTA 卡片";
        }
    }
    else if (strcmp(cmd, "reset") == 0) {
        app_set_reset_function();
        msg = "已执行恢复出厂参数设置";
    }
    else if (strcmp(cmd, "reboot") == 0) {
        /* 先回响应再延时重启，避免浏览器拿不到 ACK */
        mp_req_free(&r);
        mp_send_msg(req, "设备将在 1 秒后重启");
        vTaskDelay(pdMS_TO_TICKS(300));
        app_system_softreset();
        return ESP_OK;
    }
    else if (strcmp(cmd, "eacres") == 0) {
        /* 单片机为擦除外部 SPI Flash 芯片后重启；P4 日志/文件存储在内部 logs FAT 分区与 SD 卡，擦除 logs 存储分区后重启 */
        const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "logs");
        if (p != NULL) {
            (void)esp_partition_erase_range(p, 0, p->size);
        }
        mp_req_free(&r);
        mp_send_msg(req, "存储已擦除，设备即将重启并重建文件系统");
        vTaskDelay(pdMS_TO_TICKS(300));
        app_system_softreset();
        return ESP_OK;
    }
    else if (strcmp(cmd, "carema") == 0) {
        app_set_com_send_flag_function(CR_QUERY_IPC_IP, 1);     /* 与参考一致，app.c 内部驱动 ONVIF 搜索与上报 */
        msg = "已发起摄像机搜索（ONVIF）";
    }
    else if (strcmp(cmd, "snmpcamera1") == 0) {
        app_set_com_send_flag_function(CR_QUERY_SNMP_INFO, 1);  /* 与参考一致 */
        msg = "已下发 SNMP 查询摄像机指令";
    }
    else if (strcmp(cmd, "printlog") == 0) {
        log_request_print_all_function();
        msg = "已通过串口请求打印全部日志";
    }
    else if (strcmp(cmd, "printloginfo") == 0) {
        log_request_print_dir_function();
        msg = "已通过串口打印日志文件目录信息";
    }
    else if (strcmp(cmd, "printmib") == 0) {
        log_print_meta_function();
        msg = "已打印存储 MIB/元信息";
    }
    else if (strcmp(cmd, "clearcurrent") == 0) {
        log_clear_current_function();
        msg = "已清除当前日志批次";
    }
    else if (strcmp(cmd, "uploadfile") == 0) {
        if (upload_get_mode_function() != UPLOAD_MODE_NULL) msg = "文件上传任务已在运行中";
        else if (eth_get_tcp_status() == 2) { upload_set_upload_mode(UPLOAD_MODE_LWIP); msg = "已通过有线网络启动日志上传"; }
        else if (gsm_get_network_connect_status_function() == 1) { upload_set_upload_mode(UPLOAD_MODE_GPRS); msg = "已通过 4G 启动日志上传"; }
        else { ok = false; snprintf(err, sizeof(err), "当前有线和 4G 均未连接平台，无法上传文件"); }
    }
    else if (strcmp(cmd, "elock_unlock") == 0) {
        elock_unlock();         /* GPIO53 高电平脉冲 1s 自动释放（驱动定时器控制） */
        msg = "开锁指令已发送";
    }
    else if (strcmp(cmd, "modem_refresh") == 0) {
        gsm_get_log_function();
        msg = "已刷新 4G 流程状态并打印 AT 指令日志";
    }
    else if (strcmp(cmd, "modem_reset") == 0) {
        gsm_set_module_reset_function();
        msg = "已下发 4G 模组硬件复位，流程将重新初始化";
    }
    else if (strcmp(cmd, "modem_redial") == 0) {
        gsm_set_network_reset_function();
        gsm_set_tcp_cmd(1);
        msg = "已下发 4G PDP 重拨与平台重连";
    }
    else if (strcmp(cmd, "modem_sim1") == 0) {
        gsm_request_sim_switch(ML353_SIM_SLOT_SIM1);
        msg = "已下发切换到外置插卡 SIM1（USIM0），模组将重新选卡并注册网络";
    }
    else if (strcmp(cmd, "modem_sim2") == 0) {
        gsm_request_sim_switch(ML353_SIM_SLOT_SIM2);
        msg = "已下发切换到贴片卡 SIM2（USIM1），模组将重新选卡并注册网络";
    }
    else {
        ok = false;
        snprintf(err, sizeof(err), "不支持的指令类型：%s", cmd);
    }

    mp_req_free(&r);
    if (!ok) return mp_send_err(req, "400 Bad Request", err);
    return mp_send_msg(req, msg);
}

static esp_err_t h_photo_jpg(httpd_req_t *req)
{
    if (!web_api_require_auth(req)) return ESP_OK;
    uint32_t sz = uvc_photo_get_size();
    if (sz == 0) {
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_send(req, "尚未拍照", -1);
    }
    uint8_t *tmp = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tmp == NULL) tmp = (uint8_t *)malloc(sz);
    if (tmp == NULL) return mp_send_err(req, "500 Internal Server Error", "内存不足");
    uint32_t copied = uvc_photo_copy_jpeg(tmp, sz);
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = (copied > 0) ? httpd_resp_send(req, (const char *)tmp, (int)copied) : ESP_FAIL;
    free(tmp);
    return r;
}

/*
*********************************************************************************************************
*    函 数 名: web_param_api_register
*    功能说明: 注册全参数对齐 REST 路由（仅 3 条 URI，业务按 JSON 参数分发）
*    形    参: server httpd 句柄
*    返 回 值: esp_err_t
*********************************************************************************************************
*/
esp_err_t web_param_api_register(httpd_handle_t server)
{
    if (server == NULL) return ESP_ERR_INVALID_ARG;

    static const httpd_uri_t s_mp_routes[] = {
        { .uri = "/api/mcu/page",     .method = HTTP_GET,  .handler = h_mcu_page,     .user_ctx = NULL },
        { .uri = "/api/mcu/cmd",      .method = HTTP_POST, .handler = h_mcu_cmd,      .user_ctx = NULL },
        { .uri = "/api/mcu/photo.jpg", .method = HTTP_GET, .handler = h_photo_jpg,    .user_ctx = NULL },
    };
    for (size_t i = 0; i < sizeof(s_mp_routes) / sizeof(s_mp_routes[0]); i++) {
        esp_err_t ret = httpd_register_uri_handler(server, &s_mp_routes[i]);
        if (ret != ESP_OK) {
            ESP_LOGE(MP_TAG, "register %s failed: %s", s_mp_routes[i].uri, esp_err_to_name(ret));
            return ret;
        }
    }
    return ESP_OK;
}
