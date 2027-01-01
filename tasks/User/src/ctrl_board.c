/*
*********************************************************************************************************
*    函 数 名: 控制板串口通信协议模块
*    功能说明: ctrl_board.c
*    形    参: V1.0
*    返 回 值: 控制板参数采集、事件接收与平台上报数据供给
*    说    明: 协议取自 E:/debug/嵌入式/T113_TCP（iv_frame/iv_link/iv_status/iv_report）：
*              帧格式 [0x0F0F|0xF0F0][cmd][len_lo][len_hi][data][crc8][0xFF][0xFF]，
*              CRC-8/SMBUS（poly 0x07，init 0x00）覆盖 cmd+len+data，len 小端。
*              通信串口由 bsp_uart2.c 提供（UART2，TX=GPIO15，RX=GPIO14，115200 8N1）。
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-31   --       建立文件；成帧/CRC8/事务重传/JSON 镜像/事件/上报补齐
*        V1.1    2026-12-31   --       增加启动与每轮 0xE1 轮询链路统计日志，便于实板排障
*        V1.2    2026-12-31   --       增加链路诊断重置接口，清理临时十六进制接收转储
*        V1.3    2026-12-31   --       按 T113_TCP iv_report 重构上报与触发逻辑：不往 det 镜像灌数据；
*                                     0xC1/0xC2 置 want_report 并立即催 0xE1，全量刷新后补报；
*                                     继电器变化/ERR 故障集合变化边沿补报；链路恢复立即轮询；
*                                     上报字段恒长、取不到留空，ERR 合并本机故障码一次生成
*        V1.4    2026-12-31   --       0xC2 兼容实板嵌套 value:{...} 载荷；控制板 10s 心跳 0xFF/0xE2 降为 DEBUG
*        V1.5    2026-12-31   --       新增 ctrl_board_power_ctrl()（0xD1 电源控制），增加 power_queued 预约位，
*                                     与在飞事务联合保证同 0xD1 不并发、链路未通明确报错不假装成功
*        V1.6    2026-12-31   --       纠正 0xC1 门开事件预写镜像 DS=2 的错误：按采集板源码实证 DS 1=开 / 2=关，
*                                     0xC1 门开预写 DS=1（与随后的 0xE1 / 0xC2 DS 值一致）
*        V1.7    2026-12-31   --       增加开门触发摄像头拍照通知：0xC1 门开帧、0xC2 事件 TAG DS=1（开）、
*                                     0xE1 镜像 DS 由关/非开(2)变为开(1) 时调用 camera_photo_door_open_event()
*                                     （首次 E1 同步仅对齐初值不误拍），抓拍后存储与上传由 camera_photo 原有流程处理
*        V1.8    2026-12-31   --       初始化上报快照，避免采集失败时读取未初始化的格式化参数
*********************************************************************************************************
*/
#include "main.h"
#include "ctrl_board.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "ctrl_board";

/* ============================ 成帧器 ============================ */

typedef enum
{
    CB_ST_SEARCH0 = 0,
    CB_ST_SEARCH1,
    CB_ST_CMD,
    CB_ST_LEN_H,
    CB_ST_LEN_L,
    CB_ST_DATA,
    CB_ST_CRC,
    CB_ST_TAIL0,
    CB_ST_TAIL1
} cb_framer_state_t;

typedef struct
{
    uint16_t          sync_head;
    cb_framer_state_t state;
    uint8_t           cmd;
    uint16_t          need;
    uint16_t          got;
    uint8_t           crc;
    uint32_t          last_ms;
    uint8_t           buf[CB_FRAME_DATA_MAX];
} cb_framer_t;

/* 在飞事务：保存请求 data 原件，重传时重组同一帧 */
typedef struct
{
    uint8_t  active;
    uint8_t  cmd;
    uint8_t  retries;
    uint16_t len;
    uint32_t deadline;
    uint8_t  data[CB_FRAME_DATA_MAX];
} cb_txn_t;

typedef struct
{
    uint8_t  cmd;
    uint16_t len;
    uint8_t  data[128];
} cb_cmd_msg_t;

typedef struct
{
    cb_framer_t framer;
    cb_txn_t    txn[CB_INFLIGHT_MAX];
    uint32_t    next_poll;
    uint32_t    last_rx_ms;
    uint32_t    polls;
    uint32_t    poll_ok;
    uint32_t    poll_timeout;
    uint32_t    events;
    uint32_t    rx_bytes;
    uint32_t    tx_bytes;
    uint32_t    frames;
    uint32_t    crc_err;
    uint32_t    tail_err;
    uint32_t    too_long;
    uint32_t    noise;
    uint32_t    resets;
    uint8_t     link_up;
    bool        report_pending;
    uint8_t     power_queued;                  /* 外部 0xD1 已入队但任务尚未完成发送的预约标志 */
    bool        want_report;                   /* 事件后等待 0xE1 全量刷新再补报（对齐 T113 want_report） */
    uint32_t    err_edge_ms;                   /* 故障集合变化补报下次允许时刻 */
    char        err_sent[CB_ERR_MAX];          /* 最近一次上报携带的控制板 ERR 串，用于故障边沿判据 */
    QueueHandle_t cmd_q;
} cb_runtime_t;

static cb_runtime_t       s_cb;
static ctrl_board_status_t s_status;
static portMUX_TYPE        s_cb_lock = portMUX_INITIALIZER_UNLOCKED;
static bool                s_inited  = false;

/* ---------------------------- 工具函数 ---------------------------- */

/*
*********************************************************************************************************
*    函 数 名: cb_crc8_byte
*    功能说明: CRC-8/SMBUS 逐字节累计（poly 0x07，MSB-first，seed 为上一字节累计值）
*    形    参: crc : 累计值（首字节传 0x00）
*              b   : 当前字节
*    返 回 值: 新的累计值
*********************************************************************************************************
*/
static uint8_t cb_crc8_byte(uint8_t crc, uint8_t b)
{
    int i;

    crc ^= b;
    for (i = 0; i < 8; i++)
    {
        crc = (crc & 0x80U) ? (uint8_t)((crc << 1) ^ 0x07U) : (uint8_t)(crc << 1);
    }
    return crc;
}

/*
*********************************************************************************************************
*    函 数 名: cb_framer_goto_search
*    功能说明: 帧解析状态机回到同步字搜索态
*    形    参: fr : 成帧器
*    返 回 值: 无
*********************************************************************************************************
*/
static void cb_framer_goto_search(cb_framer_t *fr)
{
    fr->state = CB_ST_SEARCH0;
    fr->cmd   = 0;
    fr->need  = 0;
    fr->got   = 0;
    fr->crc   = 0;
}

/*
*********************************************************************************************************
*    函 数 名: cb_frame_emit
*    功能说明: 完整帧落地分发：配对在飞事务；无配对则作上报帧处理
*    形    参: cmd  : 命令字
*              data : data 段指针
*              len  : data 长度
*    返 回 值: 无
*********************************************************************************************************
*/
static void cb_frame_emit(uint8_t cmd, const uint8_t *data, uint16_t len);

/*
*********************************************************************************************************
*    函 数 名: cb_framer_feed
*    功能说明: 向成帧器喂入字节流（任意切块），完整帧在内部同步分发
*    形    参: fr     : 成帧器
*              buf    : 字节流
*              len    : 字节数
*              now_ms : 单调毫秒
*    返 回 值: 无
*********************************************************************************************************
*/
static void cb_framer_feed(cb_framer_t *fr, const uint8_t *buf, size_t len, uint32_t now_ms)
{
    size_t i;

    if (fr == NULL || buf == NULL || len == 0)
    {
        return;
    }
    fr->last_ms = now_ms;

    for (i = 0; i < len; i++)
    {
        uint8_t b = buf[i];

        switch (fr->state)
        {
        case CB_ST_SEARCH0:
            if (b == (uint8_t)(fr->sync_head >> 8))
            {
                fr->state = CB_ST_SEARCH1;
            }
            else
            {
                s_cb.noise++;
            }
            break;

        case CB_ST_SEARCH1:
            if (b == (uint8_t)(fr->sync_head & 0xFFU))
            {
                fr->state = CB_ST_CMD;
            }
            else
            {
                s_cb.noise++;
                fr->state = (b == (uint8_t)(fr->sync_head >> 8)) ? CB_ST_SEARCH1 : CB_ST_SEARCH0;
            }
            break;

        case CB_ST_CMD:
            fr->cmd   = b;
            fr->crc   = cb_crc8_byte(0x00U, b);
            fr->state = CB_ST_LEN_H;
            break;

        case CB_ST_LEN_H:
            fr->need  = b; /* 小端：高字节在后 */
            fr->crc   = cb_crc8_byte(fr->crc, b);
            fr->state = CB_ST_LEN_L;
            break;

        case CB_ST_LEN_L:
            fr->need = (uint16_t)(fr->need | ((uint16_t)b << 8));
            fr->crc  = cb_crc8_byte(fr->crc, b);
            if (fr->need > CB_FRAME_DATA_MAX)
            {
                s_cb.too_long++;
                cb_framer_goto_search(fr);
            }
            else
            {
                fr->got   = 0;
                fr->state = (fr->need == 0U) ? CB_ST_CRC : CB_ST_DATA;
            }
            break;

        case CB_ST_DATA:
            fr->crc = cb_crc8_byte(fr->crc, b);
            fr->buf[fr->got++] = b;
            if (fr->got == fr->need)
            {
                fr->state = CB_ST_CRC;
            }
            break;

        case CB_ST_CRC:
            if (b != fr->crc)
            {
                s_cb.crc_err++;
                cb_framer_goto_search(fr);
            }
            else
            {
                fr->state = CB_ST_TAIL0;
            }
            break;

        case CB_ST_TAIL0:
            if (b == 0xFFU)
            {
                fr->state = CB_ST_TAIL1;
            }
            else
            {
                s_cb.tail_err++;
                cb_framer_goto_search(fr);
            }
            break;

        case CB_ST_TAIL1:
            if (b == 0xFFU)
            {
                uint8_t was_up = s_cb.link_up;

                s_cb.frames++;
                s_cb.link_up = 1;
                if (!was_up)
                {
                    /* 链路首次/恢复上线：立即发 0xE1 重建全量镜像（对齐 T113 on_link_change） */
                    s_cb.next_poll = now_ms;
                }
                cb_frame_emit(fr->cmd, fr->buf, fr->need);
                cb_framer_goto_search(fr);
            }
            else
            {
                s_cb.tail_err++;
                cb_framer_goto_search(fr);
            }
            break;

        default:
            s_cb.noise++;
            cb_framer_goto_search(fr);
            break;
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_board_build_frame
*    功能说明: 组装下行帧 [head][cmd][len_lo][len_hi][data][crc8][FF][FF]
*    形    参: cmd      : 命令字
*              data     : data 段（可为 NULL，此时 len 必须为 0）
*              len      : data 长度
*              out      : 输出缓冲
*              out_size : 输出缓冲容量
*    返 回 值: >0 写入总字节数；<0 错误码（-1 参数错，-2 超长，-3 缓冲不足）
*********************************************************************************************************
*/
int ctrl_board_build_frame(uint8_t cmd, const void *data, uint16_t len,
                           uint8_t *out, uint32_t out_size)
{
    uint8_t crc = 0;
    uint32_t total = (uint32_t)CB_FRAME_OVERHEAD + len;
    uint16_t i;

    if (out == NULL || (data == NULL && len != 0U))
    {
        return -1;
    }
    if (len > CB_FRAME_DATA_MAX)
    {
        return -2;
    }
    if (out_size < total)
    {
        return -3;
    }

    out[0] = (uint8_t)(CB_FRAME_HEAD_DOWN >> 8);
    out[1] = (uint8_t)(CB_FRAME_HEAD_DOWN & 0xFFU);
    out[2] = cmd;
    out[3] = (uint8_t)(len & 0xFFU);
    out[4] = (uint8_t)(len >> 8);
    if (len != 0U)
    {
        memcpy(&out[5], data, len);
    }

    crc = cb_crc8_byte(crc, out[2]);
    crc = cb_crc8_byte(crc, out[3]);
    crc = cb_crc8_byte(crc, out[4]);
    for (i = 0; i < len; i++)
    {
        crc = cb_crc8_byte(crc, out[5 + i]);
    }
    out[5 + len] = crc;
    out[6 + len] = 0xFFU;
    out[7 + len] = 0xFFU;
    return (int)total;
}

/* ============================ 扁平 JSON 解析 ============================ */

static const char *cb_json_skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
    {
        p++;
    }
    return p;
}

/*
*********************************************************************************************************
*    函 数 名: cb_json_flat_complete
*    功能说明: 校验控制板应答为完整单层 JSON 对象（无嵌套/无转义）
*    形    参: json : NUL 结尾串
*    返 回 值: 1=合法；0=不合法
*********************************************************************************************************
*/
static int cb_json_flat_complete(const char *json)
{
    const char *p = cb_json_skip_ws(json);
    char *endp;

    if (*p++ != '{')
    {
        return 0;
    }
    p = cb_json_skip_ws(p);
    if (*p == '}')
    {
        return *cb_json_skip_ws(p + 1) == '\0';
    }
    for (;;)
    {
        if (*p++ != '"')
        {
            return 0;
        }
        while (*p != '\0' && *p != '"')
        {
            if (*p == '\\')
            {
                return 0;
            }
            p++;
        }
        if (*p++ != '"')
        {
            return 0;
        }
        p = cb_json_skip_ws(p);
        if (*p++ != ':')
        {
            return 0;
        }
        p = cb_json_skip_ws(p);
        if (*p == '"')
        {
            p++;
            while (*p != '\0' && *p != '"')
            {
                if (*p == '\\')
                {
                    return 0;
                }
                p++;
            }
            if (*p++ != '"')
            {
                return 0;
            }
        }
        else
        {
            if (*p != '-' && (*p < '0' || *p > '9'))
            {
                return 0;
            }
            (void)strtod(p, &endp);
            if (endp == p)
            {
                return 0;
            }
            p = endp;
        }
        p = cb_json_skip_ws(p);
        if (*p == '}')
        {
            return *cb_json_skip_ws(p + 1) == '\0';
        }
        if (*p++ != ',')
        {
            return 0;
        }
        p = cb_json_skip_ws(p);
    }
}

/*
*********************************************************************************************************
*    函 数 名: cb_json_value_pos
*    功能说明: 定位 "<key>" : 后的值起始位置
*    形    参: json : JSON 串
*              key  : 键名
*    返 回 值: 值起始指针；找不到返回 NULL
*********************************************************************************************************
*/
static const char *cb_json_value_pos(const char *json, const char *key)
{
    char pat[28];
    const char *p;

    if (json == NULL || key == NULL)
    {
        return NULL;
    }
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(json, pat);
    if (p == NULL)
    {
        return NULL;
    }
    p = cb_json_skip_ws(p + strlen(pat));
    if (*p != ':')
    {
        return NULL;
    }
    return cb_json_skip_ws(p + 1);
}

static int cb_json_get_double(const char *json, const char *key, double *out)
{
    const char *p = cb_json_value_pos(json, key);
    char *endp;

    if (p == NULL || out == NULL)
    {
        return 0;
    }
    if (*p != '-' && (*p < '0' || *p > '9') && *p != '.')
    {
        return 0;
    }
    *out = strtod(p, &endp);
    return (endp != p) ? 1 : 0;
}

static int cb_json_get_long(const char *json, const char *key, long *out)
{
    const char *p = cb_json_value_pos(json, key);
    char *endp;

    if (p == NULL || out == NULL)
    {
        return 0;
    }
    if (*p != '-' && (*p < '0' || *p > '9'))
    {
        return 0;
    }
    *out = strtol(p, &endp, 10);
    return (endp != p) ? 1 : 0;
}

static int cb_json_get_string(const char *json, const char *key, char *out, size_t out_size)
{
    const char *p = cb_json_value_pos(json, key);
    const char *q;
    size_t n;

    if (p == NULL || out == NULL || out_size == 0 || *p != '"')
    {
        return 0;
    }
    p++;
    q = p;
    while (*q != '\0' && *q != '"')
    {
        q++;
    }
    n = (size_t)(q - p);
    if (n >= out_size)
    {
        n = out_size - 1;
    }
    memcpy(out, p, n);
    out[n] = '\0';
    return 1;
}

/* 故障码原文字符白名单清洗（数字、A-F、逗号、分号、等号、空格、x/X） */
static void cb_err_sanitize(char *s)
{
    size_t r = 0, w = 0;

    if (s == NULL)
    {
        return;
    }
    while (s[r] != '\0')
    {
        char c = s[r++];

        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
            (c >= 'A' && c <= 'F') || c == ',' || c == ';' || c == '=' ||
            c == ' ' || c == 'x' || c == 'X')
        {
            s[w++] = c;
        }
    }
    s[w] = '\0';
}

/* ============================ 状态镜像 ============================ */

/*
*********************************************************************************************************
*    函 数 名: ctrl_board_init
*    功能说明: 清零控制板状态镜像、帧解析器与命令队列（幂等）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void ctrl_board_init(void)
{
    if (s_inited)
    {
        return;
    }
    memset(&s_cb, 0, sizeof(s_cb));
    memset(&s_status, 0, sizeof(s_status));
    s_cb.framer.sync_head = CB_FRAME_HEAD_UP;
    s_cb.framer.state     = CB_ST_SEARCH0;
    snprintf(s_cb.err_sent, sizeof(s_cb.err_sent), "0");
    s_cb.cmd_q = xQueueCreate(CB_CMD_Q_DEPTH, sizeof(cb_cmd_msg_t));
    s_inited = true;
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_board_snapshot
*    功能说明: 临界区拷贝一份控制板状态镜像（供上报与 Web 读取）
*    形    参: out : 输出结构
*    返 回 值: true=成功；false=参数非法或尚未初始化
*********************************************************************************************************
*/
bool ctrl_board_snapshot(ctrl_board_status_t *out)
{
    if (out == NULL || !s_inited)
    {
        return false;
    }
    taskENTER_CRITICAL(&s_cb_lock);
    *out = s_status;
    taskEXIT_CRITICAL(&s_cb_lock);
    return true;
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_board_stats
*    功能说明: 拷贝控制板串口链路统计
*    形    参: out : 输出结构
*    返 回 值: true=成功；false=参数非法或尚未初始化
*********************************************************************************************************
*/
bool ctrl_board_stats(ctrl_board_stats_t *out)
{
    uint32_t now;

    if (out == NULL || !s_inited)
    {
        return false;
    }
    taskENTER_CRITICAL(&s_cb_lock);
    memset(out, 0, sizeof(*out));
    out->frames       = s_cb.frames;
    out->crc_err      = s_cb.crc_err;
    out->tail_err     = s_cb.tail_err;
    out->too_long     = s_cb.too_long;
    out->noise        = s_cb.noise;
    out->resets       = s_cb.resets;
    out->polls        = s_cb.polls;
    out->poll_ok      = s_cb.poll_ok;
    out->poll_timeout = s_cb.poll_timeout;
    out->events       = s_cb.events;
    out->rx_bytes     = s_cb.rx_bytes;
    out->tx_bytes     = s_cb.tx_bytes;
    out->link_up      = s_cb.link_up;
    now = (uint32_t)(esp_timer_get_time() / 1000);
    out->age_ms = (s_cb.last_rx_ms == 0U) ? 0xFFFFFFFFU : (now - s_cb.last_rx_ms);
    taskEXIT_CRITICAL(&s_cb_lock);
    return true;
}

/*
*********************************************************************************************************
*    函 数 名: cb_apply_query
*    功能说明: 处理 0xE1 全量应答 JSON，事务式替换状态镜像；
*              继电器变化或存在 want_report 时触发平台补报（对齐 T113 rep_apply_query）
*    形    参: json : JSON 原文（不要求 NUL 结尾）
*              len  : 长度
*    返 回 值: true=镜像已刷新；false=坏应答保留旧镜像
*********************************************************************************************************
*/
static bool cb_apply_query(const uint8_t *json, uint16_t len)
{
    char buf[CB_FRAME_DATA_MAX];
    ctrl_board_status_t next;
    double d;
    long l;
    unsigned relay_seen = 0, chv_seen = 0, cha_seen = 0, power_seen = 0, elec_seen = 0;
    int i;
    char key[16];
    int32_t prev_relay[3];
    uint8_t had_relay;
    bool relay_moved;
    bool door_open_edge = false;
    int32_t prev_ds = 2;
    uint8_t had_ds = 0;

    if (json == NULL || len == 0U || len >= sizeof(buf) || memchr(json, '\0', len) != NULL)
    {
        return false;
    }
    memcpy(buf, json, len);
    buf[len] = '\0';
    if (!cb_json_flat_complete(buf))
    {
        ESP_LOGW(TAG, "E1 JSON incomplete (%u B)", (unsigned)len);
        return false;
    }

    memset(&next, 0, sizeof(next));
    if (cb_json_get_double(buf, "V", &d)) { next.data.V = (float)d; next.valid.V = 1; }
    if (cb_json_get_double(buf, "A", &d)) { next.data.A = (float)d; next.valid.A = 1; }
    if (cb_json_get_double(buf, "H", &d)) { next.data.H = (float)d; next.valid.H = 1; }
    if (cb_json_get_double(buf, "T", &d)) { next.data.T = (float)d; next.valid.T = 1; }
    if (cb_json_get_long(buf, "DS", &l))  { next.data.DS = (int32_t)l; next.valid.DS = 1; }
    if (cb_json_get_long(buf, "P", &l))   { next.data.P = (int32_t)l; next.valid.P = 1; }
    if (cb_json_get_long(buf, "SPD", &l)) { next.data.SPD = (int32_t)l; next.valid.SPD = 1; }
    if (cb_json_get_long(buf, "PA", &l))  { next.data.PA = (int32_t)l; next.valid.PA = 1; }
    if (cb_json_get_long(buf, "PV", &l))  { next.data.PV = (int32_t)l; next.valid.PV = 1; }
    (void)cb_json_get_string(buf, "APOWER", next.data.APOWER, sizeof(next.data.APOWER));
    (void)cb_json_get_string(buf, "AKW", next.data.AKW, sizeof(next.data.AKW));
    if (cb_json_get_string(buf, "ERR", next.data.ERR, sizeof(next.data.ERR)))
    {
        cb_err_sanitize(next.data.ERR);
        next.valid.ERR = 1;
    }

    if (cb_json_get_long(buf, "hv", &l)) { next.data.hv = (int32_t)l; next.valid.hv = 1; }
    if (cb_json_get_long(buf, "lv", &l)) { next.data.lv = (int32_t)l; next.valid.lv = 1; }
    if (cb_json_get_long(buf, "ov", &l)) { next.data.ov = (int32_t)l; next.valid.ov = 1; }
    if (cb_json_get_long(buf, "tu", &l)) { next.data.tu = (int32_t)l; next.valid.tu = 1; }
    if (cb_json_get_long(buf, "tl", &l)) { next.data.tl = (int32_t)l; next.valid.tl = 1; }
    if (cb_json_get_long(buf, "hu", &l)) { next.data.hu = (int32_t)l; next.valid.hu = 1; }
    if (cb_json_get_long(buf, "hl", &l)) { next.data.hl = (int32_t)l; next.valid.hl = 1; }
    if (cb_json_get_long(buf, "sl", &l)) { next.data.sl = (int32_t)l; next.valid.sl = 1; }
    if (cb_json_get_long(buf, "ld", &l)) { next.data.ld = (int32_t)l; next.valid.ld = 1; }

    for (i = 0; i < 3; i++)
    {
        snprintf(key, sizeof(key), "RELAY%d", i + 1);
        if (cb_json_get_long(buf, key, &l)) { next.data.RELAY[i] = (int32_t)l; relay_seen++; }
        snprintf(key, sizeof(key), "CHV%d", i + 1);
        if (cb_json_get_double(buf, key, &d)) { next.data.CHV[i] = (float)d; chv_seen++; }
        snprintf(key, sizeof(key), "CHA%d", i + 1);
        if (cb_json_get_double(buf, key, &d)) { next.data.CHA[i] = (float)d; cha_seen++; }
        snprintf(key, sizeof(key), "POWER%d", i + 1);
        if (cb_json_get_double(buf, key, &d)) { next.data.POWER[i] = (float)d; power_seen++; }
        snprintf(key, sizeof(key), "ELEC%d", i + 1);
        if (cb_json_get_double(buf, key, &d)) { next.data.ELEC[i] = (float)d; elec_seen++; }
    }
    next.valid.RELAY = (relay_seen == 3U);
    next.valid.CHV   = (chv_seen == 3U);
    next.valid.CHA   = (cha_seen == 3U);
    next.valid.POWER = (power_seen == 3U);
    next.valid.ELEC  = (elec_seen == 3U);

    /* 无任何已识别字段视为坏应答，保留上一次镜像 */
    if (!(next.valid.V || next.valid.A || next.valid.H || next.valid.T ||
          next.valid.DS || next.valid.P || next.valid.SPD || next.valid.PA ||
          next.valid.PV || next.valid.hv || next.valid.lv || next.valid.ov ||
          next.valid.tu || next.valid.tl || next.valid.hu || next.valid.hl ||
          next.valid.sl || next.valid.ld || next.data.APOWER[0] ||
          next.data.AKW[0] || relay_seen || chv_seen || cha_seen ||
          power_seen || elec_seen || next.valid.ERR))
    {
        ESP_LOGW(TAG, "E1 JSON has no known key (%u B)", (unsigned)len);
        return false;
    }

    taskENTER_CRITICAL(&s_cb_lock);
    had_relay = (uint8_t)s_status.valid.RELAY;
    for (i = 0; i < 3; i++)
    {
        prev_relay[i] = s_status.data.RELAY[i];
    }
    had_ds = (uint8_t)s_status.valid.DS;
    prev_ds = s_status.data.DS;
    /* 0xE1 镜像 DS 由非开变为开(1)（兜底 0xC1/0xC2 丢帧场景）；首次拿到有效 DS 仅对齐初值不触发 */
    if (had_ds != 0U && prev_ds != 1 && next.valid.DS != 0U && next.data.DS == 1)
    {
        door_open_edge = true;
    }
    next.update_tick = (uint32_t)(esp_timer_get_time() / 1000);
    s_status.data  = next.data;
    s_status.valid = next.valid;
    s_status.update_tick = next.update_tick;

    /* 继电器一变就上报（不区分来源），与 want_report 去重只报一帧；日常 30s 轮询仅刷新镜像不额外上报 */
    relay_moved = (had_relay != 0U && next.valid.RELAY != 0U &&
                   (prev_relay[0] != next.data.RELAY[0] ||
                    prev_relay[1] != next.data.RELAY[1] ||
                    prev_relay[2] != next.data.RELAY[2]));
    if (relay_moved || s_cb.want_report)
    {
        bool ev_report = s_cb.want_report;

        s_cb.want_report = false;
        s_cb.report_pending = true;
        taskEXIT_CRITICAL(&s_cb_lock);
        if (relay_moved)
        {
            ESP_LOGI(TAG, "relay changed %ld,%ld,%ld -> %ld,%ld,%ld (event=%d), report",
                     (long)prev_relay[0], (long)prev_relay[1], (long)prev_relay[2],
                     (long)next.data.RELAY[0], (long)next.data.RELAY[1],
                     (long)next.data.RELAY[2], (int)ev_report);
        }
    }
    else
    {
        taskEXIT_CRITICAL(&s_cb_lock);
    }

    if (door_open_edge)
    {
        ESP_LOGI(TAG, "E1 DS changed to open(1), notify camera");
        camera_photo_door_open_event();
    }

    s_cb.poll_ok++;
    ESP_LOGI(TAG, "E1 reply (%u B): %s", (unsigned)len, buf);
    return true;
}

/*
*********************************************************************************************************
*    函 数 名: cb_apply_event
*    功能说明: 处理 0xC2 事件 JSON（{"key":"mcuEvent","<TAG>":<value>}）按 TAG 增量刷新
*    形    参: json : JSON 原文
*              len  : 长度
*    返 回 值: 无
*********************************************************************************************************
*/
static void cb_apply_event(const uint8_t *json, uint16_t len)
{
    char buf[256];
    const char *p;
    bool door_open = false;

    if (json == NULL || len == 0U)
    {
        return;
    }
    if (len >= sizeof(buf))
    {
        len = (uint16_t)(sizeof(buf) - 1U);
    }
    memcpy(buf, json, len);
    buf[len] = '\0';
    p = strstr(buf, "\"mcuEvent\"");
    if (p == NULL)
    {
        return;
    }
    p += strlen("\"mcuEvent\"");

    taskENTER_CRITICAL(&s_cb_lock);
    while (*p != '\0' && *p != '}')
    {
        char tag[12] = {0};
        char val[CB_ERR_MAX] = {0};
        const char *colon, *comma, *e;
        size_t n;

        while (*p == ' ' || *p == ',' || *p == '\r' || *p == '\n' || *p == '\t')
        {
            p++;
        }
        if (*p == '}' || *p == '\0')
        {
            break;
        }
        colon = strchr(p, ':');
        if (colon == NULL || colon <= p + 2)
        {
            break;
        }
        n = (size_t)(colon - p - 2);
        if (n >= sizeof(tag))
        {
            n = sizeof(tag) - 1;
        }
        {
            const char *q = p + 1;
            size_t k;

            for (k = 0; k < n && *q != '"'; k++, q++)
            {
                tag[k] = *q;
            }
            tag[k] = '\0';
        }
        p = colon + 1;
        while (*p == ' ' || *p == '\t')
        {
            p++;
        }
        if (*p == '{')
        {
            /* 实板 0xC2 常为嵌套格式 {"key":"mcuEvent","value":{"DS":1}}：进入子对象继续解析 TAG */
            p++;
            continue;
        }
        if (*p == '"')
        {
            p++;
            e = p;
            while (*e != '\0' && *e != '"')
            {
                e++;
            }
            n = (size_t)(e - p);
            if (n >= sizeof(val))
            {
                n = sizeof(val) - 1;
            }
            memcpy(val, p, n);
            val[n] = '\0';
            p = (*e != '\0') ? e + 1 : e;
        }
        else
        {
            e = p;
            while (*e != '\0' && *e != ',' && *e != '}')
            {
                e++;
            }
            n = (size_t)(e - p);
            if (n >= sizeof(val))
            {
                n = sizeof(val) - 1;
            }
            memcpy(val, p, n);
            val[n] = '\0';
            p = e;
        }

        if (strcmp(tag, "DS") == 0)
        {
            s_status.data.DS = (int32_t)atol(val);
            s_status.valid.DS = 1;
            /* 采集板仅在开门沿上报 DOOR_ALARM DS=1（关门沿为 DS=2，见采集板 alarm.c/com.c） */
            if (s_status.data.DS == 1)
            {
                door_open = true;
            }
        }
        else if (strcmp(tag, "P") == 0)   { s_status.data.P = (int32_t)atol(val); s_status.valid.P = 1; }
        else if (strcmp(tag, "SPD") == 0) { s_status.data.SPD = (int32_t)atol(val); s_status.valid.SPD = 1; }
        else if (strcmp(tag, "T") == 0)   { s_status.data.T = (float)atof(val); s_status.valid.T = 1; }
        else if (strcmp(tag, "H") == 0)   { s_status.data.H = (float)atof(val); s_status.valid.H = 1; }
        else if (strcmp(tag, "PA") == 0)  { s_status.data.PA = (int32_t)atol(val); s_status.valid.PA = 1; }
        else if (strcmp(tag, "PV") == 0)  { s_status.data.PV = (int32_t)atol(val); s_status.valid.PV = 1; }
        else if (strcmp(tag, "MIU") == 0) { s_status.data.MIU = (int32_t)atol(val); s_status.valid.MIU = 1; }
        else if (strcmp(tag, "WATER") == 0) { s_status.data.WATER = (int32_t)atol(val); s_status.valid.WATER = 1; }
        else if (strcmp(tag, "ERR") == 0)
        {
            snprintf(s_status.data.ERR, sizeof(s_status.data.ERR), "%s", val);
            cb_err_sanitize(s_status.data.ERR);
            s_status.valid.ERR = 1;
        }
        s_status.update_tick = (uint32_t)(esp_timer_get_time() / 1000);

        comma = strchr(p, ',');
        if (comma == NULL)
        {
            break;
        }
        p = comma + 1;
    }
    taskEXIT_CRITICAL(&s_cb_lock);

    if (door_open)
    {
        camera_photo_door_open_event();
    }
}

/*
*********************************************************************************************************
*    函 数 名: cb_frame_emit
*    功能说明: 完整上行帧分发（由成帧器同步回调）
*    形    参: cmd  : 命令字
*              data : data 段
*              len  : data 长度
*    返 回 值: 无
*********************************************************************************************************
*/
static void cb_frame_emit(uint8_t cmd, const uint8_t *data, uint16_t len)
{
    int i;
    int slot = -1;

    /* 配对同 cmd 在飞事务，先摘槽再处理，避免回调内再发帧时复用该槽 */
    for (i = 0; i < CB_INFLIGHT_MAX; i++)
    {
        if (s_cb.txn[i].active && s_cb.txn[i].cmd == cmd)
        {
            slot = i;
            break;
        }
    }
    if (slot >= 0)
    {
        memset(&s_cb.txn[slot], 0, sizeof(s_cb.txn[slot]));
    }

    if (cmd == CB_CMD_QUERY)
    {
        /* 正常应答与迟到应答都按全量镜像处理；若补报还在等全量而本帧解析失败，立即再催一次 0xE1 */
        if (!cb_apply_query(data, len) && s_cb.want_report)
        {
            s_cb.next_poll = (uint32_t)(esp_timer_get_time() / 1000) + CB_POLL_RETRY_MS;
        }
    }
    else if (cmd == CB_CMD_DOOR)
    {
        /* 0xC1 箱门开启：按采集板源码 DS 编码记 DS=1（开），随后立即催 0xE1 取全量，全量刷新后再上报 */
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);

        taskENTER_CRITICAL(&s_cb_lock);
        s_status.data.DS = 1;
        s_status.valid.DS = 1;
        s_status.update_tick = now;
        s_cb.events++;
        s_cb.want_report = true;
        s_cb.next_poll = now;
        taskEXIT_CRITICAL(&s_cb_lock);

        /* 0xC1 即采集板门磁开门沿事件：直接触发一次开门抓拍（存储与上传沿用 camera_photo 原逻辑） */
        camera_photo_door_open_event();
    }
    else if (cmd == CB_CMD_EVENT)
    {
        /* 0xC2 事件：判据只有命令字——按 TAG 增量更新镜像后催 0xE1 取全量再上报，突发事件由 want_report 合并 */
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);

        taskENTER_CRITICAL(&s_cb_lock);
        s_cb.events++;
        s_cb.want_report = true;
        s_cb.next_poll = now;
        taskEXIT_CRITICAL(&s_cb_lock);
        cb_apply_event(data, len);
    }
    else if (cmd == 0xFFU || cmd == 0xE2U)
    {
        /* 控制板每 10s 主动推的心跳/状态通告帧：T113 只作 DEBUG 留痕，不参与 0xE1 事务配对 */
        ESP_LOGD(TAG, "board heartbeat cmd 0x%02X data=%02X", (unsigned)cmd, (len > 0U) ? data[0] : 0U);
    }
    else
    {
        ESP_LOGD(TAG, "up unhandled cmd 0x%02X (%u B)", (unsigned)cmd, (unsigned)len);
    }
}

/* ============================ 发送与事务 ============================ */

/*
*********************************************************************************************************
*    函 数 名: cb_uart_write_frame
*    功能说明: 通过控制板串口发送一帧并累计发送字节数
*    形    参: frame : 帧缓冲
*              len   : 帧长
*    返 回 值: 0=成功；-1=失败
*********************************************************************************************************
*/
static int cb_uart_write_frame(const uint8_t *frame, uint16_t len)
{
    int sent = ctrl_uart_send(frame, len);

    if (sent != (int)len)
    {
        ESP_LOGW(TAG, "uart write %d/%u", sent, (unsigned)len);
        return -1;
    }
    s_cb.tx_bytes += len;
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: cb_txn_send
*    功能说明: 发起一笔带应答配对的事务（同 cmd 在飞时拒绝）
*    形    参: cmd : 命令字
*              data: 请求 data
*              len : data 长度
*    返 回 值: 0=成功；<0=失败
*********************************************************************************************************
*/
static int cb_txn_send(uint8_t cmd, const void *data, uint16_t len)
{
    uint8_t frame[CB_FRAME_MAX];
    int n;
    int i;
    int slot = -1;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    uint32_t timeout = ((cmd == CB_CMD_POWER || cmd == CB_CMD_REBOOT) &&
                        CB_CTRL_TIMEOUT_MS != 0U) ? CB_CTRL_TIMEOUT_MS : CB_TXN_TIMEOUT_MS;

    if (len > CB_FRAME_DATA_MAX || (data == NULL && len != 0U))
    {
        return -1;
    }
    for (i = 0; i < CB_INFLIGHT_MAX; i++)
    {
        if (s_cb.txn[i].active)
        {
            if (s_cb.txn[i].cmd == cmd)
            {
                return -2; /* 同 cmd 并发：协议无法区分应答归属 */
            }
        }
        else if (slot < 0)
        {
            slot = i;
        }
    }
    if (slot < 0)
    {
        return -3;
    }
    n = ctrl_board_build_frame(cmd, data, len, frame, sizeof(frame));
    if (n <= 0)
    {
        return -4;
    }
    if (cb_uart_write_frame(frame, (uint16_t)n) != 0)
    {
        return -5;
    }

    s_cb.txn[slot].active   = 1;
    s_cb.txn[slot].cmd      = cmd;
    s_cb.txn[slot].retries  = 0;
    s_cb.txn[slot].len      = len;
    s_cb.txn[slot].deadline = now + timeout;
    if (len != 0U)
    {
        memcpy(s_cb.txn[slot].data, data, len);
    }
    if (cmd == CB_CMD_QUERY)
    {
        s_cb.polls++;
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: cb_txn_tick
*    功能说明: 驱动成帧超时与事务超时重传
*    形    参: now_ms : 当前单调毫秒
*    返 回 值: 无
*********************************************************************************************************
*/
static void cb_txn_tick(uint32_t now_ms)
{
    int i;

    if (s_cb.framer.state != CB_ST_SEARCH0 &&
        (int32_t)(now_ms - s_cb.framer.last_ms) >= (int32_t)CB_GAP_MS)
    {
        s_cb.resets++;
        cb_framer_goto_search(&s_cb.framer);
    }

    for (i = 0; i < CB_INFLIGHT_MAX; i++)
    {
        uint8_t frame[CB_FRAME_MAX];
        int n;

        if (!s_cb.txn[i].active || (int32_t)(now_ms - s_cb.txn[i].deadline) < 0)
        {
            continue;
        }
        /* 控制命令不重传；查询最多重传 CB_TXN_MAX_RETRIES 次 */
        if (s_cb.txn[i].cmd != CB_CMD_POWER &&
            s_cb.txn[i].cmd != CB_CMD_REBOOT &&
            s_cb.txn[i].retries < CB_TXN_MAX_RETRIES)
        {
            n = ctrl_board_build_frame(s_cb.txn[i].cmd, s_cb.txn[i].data,
                                       s_cb.txn[i].len, frame, sizeof(frame));
            s_cb.txn[i].retries++;
            s_cb.txn[i].deadline = now_ms + CB_TXN_TIMEOUT_MS;
            if (n > 0 && cb_uart_write_frame(frame, (uint16_t)n) == 0)
            {
                continue;
            }
        }
        {
            uint8_t expired_cmd = s_cb.txn[i].cmd;

            memset(&s_cb.txn[i], 0, sizeof(s_cb.txn[i]));
            if (expired_cmd == CB_CMD_QUERY)
            {
                if (s_cb.poll_timeout < 0xFFFFFFFFU)
                {
                    s_cb.poll_timeout++;
                }
                /* 等待全量补报期间 0xE1 超时：不等 30s 周期，按重试间隔继续催（对齐 T113 on_link_done） */
                if (s_cb.want_report)
                {
                    s_cb.next_poll = now_ms + CB_POLL_RETRY_MS;
                }
            }
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: cb_uart_drain
*    功能说明: 抽干控制板串口接收缓冲并喂入成帧器
*    形    参: now_ms : 当前单调毫秒
*    返 回 值: 无
*********************************************************************************************************
*/
static void cb_uart_drain(uint32_t now_ms)
{
    uint8_t rx[256];
    int rd;

    for (;;)
    {
        rd = ctrl_uart_read(rx, sizeof(rx), 0);
        if (rd <= 0)
        {
            break;
        }
        s_cb.rx_bytes += (uint32_t)rd;
        s_cb.last_rx_ms = now_ms;
        cb_framer_feed(&s_cb.framer, rx, (size_t)rd, now_ms);
    }
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_board_send_cmd
*    功能说明: 入队一条控制板下行命令，由通信任务统一发出（线程安全）
*    形    参: cmd  : 命令字
*              data : 命令 data
*              len  : data 长度（上限 128 字节）
*    返 回 值: 0=入队成功；<0=失败
*********************************************************************************************************
*/
int ctrl_board_send_cmd(uint8_t cmd, const void *data, uint16_t len)
{
    cb_cmd_msg_t msg;

    if (!s_inited || s_cb.cmd_q == NULL)
    {
        return -1;
    }
    if (len > sizeof(msg.data) || (data == NULL && len != 0U))
    {
        return -2;
    }
    memset(&msg, 0, sizeof(msg));
    msg.cmd = cmd;
    msg.len = len;
    if (len != 0U)
    {
        memcpy(msg.data, data, len);
    }
    return (xQueueSend(s_cb.cmd_q, &msg, 0) == pdTRUE) ? 0 : -3;
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_board_send_thresh
*    功能说明: 下发 0xF1 阈值 JSON（值为 0 的项由调用方省略，参考 T113_TCP 口径）
*    形    参: json : JSON 串
*              len  : 长度
*    返 回 值: 0=入队成功；<0=失败
*********************************************************************************************************
*/
int ctrl_board_send_thresh(const char *json, uint16_t len)
{
    if (json == NULL || len == 0U)
    {
        return -1;
    }
    return ctrl_board_send_cmd(CB_CMD_THRESH, json, len);
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_board_request_poll
*    功能说明: 请求尽快补发一次 0xE1 查询（只改时刻表，不直接发帧）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
/*
*********************************************************************************************************
*    函 数 名: ctrl_board_power_ctrl
*    功能说明: 下发 0xD1 电源控制（对齐 T113 on_plat_relay / iv_recovery_build_payload）：
*              组装 {"port":ch-1,"status":status} 并预约入队；链路未通或同命令在飞时直接返回失败，
*              由调用方回复平台/Web 失败，绝不“没下发却报成功”。
*    形    参: ch     : 通道号（1~3，对应控制板第 1~3 路）
*              status : 控制板 0xD1 动作码（0=断开 / 1=闭合 / 2=重启，采集板自行完成断电再上电）
*    返 回 值: 0=已入队待发送；-1=参数非法；-2=模块未初始化/队列满；-3=同命令在飞（忙）；-4=链路未通
*********************************************************************************************************
*/
int ctrl_board_power_ctrl(uint8_t ch, uint8_t status)
{
    char json[32];
    int len;
    int rc;
    int i;

    if (ch < 1U || ch > 3U || status > 2U)
    {
        return -1;
    }
    if (!s_inited || s_cb.cmd_q == NULL)
    {
        return -2;
    }

    /* 预约与在飞检查在临界区内完成；power_queued 一直保持到任务把事务槽置 active 之后才清零，
     * 因此不会出现“刚查完没在飞、别人抢先入队”的窗口。 */
    taskENTER_CRITICAL(&s_cb_lock);
    if (!s_cb.link_up)
    {
        taskEXIT_CRITICAL(&s_cb_lock);
        return -4;
    }
    if (s_cb.power_queued)
    {
        taskEXIT_CRITICAL(&s_cb_lock);
        return -3;
    }
    for (i = 0; i < CB_INFLIGHT_MAX; i++)
    {
        if (s_cb.txn[i].active && s_cb.txn[i].cmd == CB_CMD_POWER)
        {
            taskEXIT_CRITICAL(&s_cb_lock);
            return -3;
        }
    }
    s_cb.power_queued = 1U;
    taskEXIT_CRITICAL(&s_cb_lock);

    len = snprintf(json, sizeof(json), "{\"port\":%u,\"status\":%u}",
                   (unsigned)(ch - 1U), (unsigned)status);
    if (len <= 0 || len >= (int)sizeof(json))
    {
        taskENTER_CRITICAL(&s_cb_lock);
        s_cb.power_queued = 0U;
        taskEXIT_CRITICAL(&s_cb_lock);
        return -1;
    }

    rc = ctrl_board_send_cmd(CB_CMD_POWER, json, (uint16_t)len);
    if (rc != 0)
    {
        taskENTER_CRITICAL(&s_cb_lock);
        s_cb.power_queued = 0U;
        taskEXIT_CRITICAL(&s_cb_lock);
        return rc;
    }

    /* 催一次 0xE1 回读继电器镜像（0xD1 应答不进镜像；继电器变化边沿会自动触发平台补报） */
    ctrl_board_request_poll();
    ESP_LOGI(TAG, "0xD1 queued ch=%u status=%u %s", (unsigned)ch, (unsigned)status, json);
    return 0;
}

void ctrl_board_request_poll(void)
{
    if (!s_inited)
    {
        return;
    }
    taskENTER_CRITICAL(&s_cb_lock);
    s_cb.next_poll = (uint32_t)(esp_timer_get_time() / 1000);
    taskEXIT_CRITICAL(&s_cb_lock);
}

/* ============================ 上报数据装配（对齐 T113 iv_report） ============================ */

#define CB_FAULT_MAX        (32U)                       /* 与 T113 IV_FAULT_MAX 一致 */
#define CB_FAULT_STR_MAX    (CB_FAULT_MAX * 2U * 9U + 8U)

/*
*********************************************************************************************************
*    函 数 名: cb_appendf
*    功能说明: 有界格式化追加到 NUL 结尾的上报串（放不下时告警，绝不越界）
*    形    参: data : 上报缓冲（NUL 结尾）
*              cap  : 缓冲容量
*              fmt  : 格式串
*              ...  : 可变参数
*    返 回 值: 无
*********************************************************************************************************
*/
static void cb_appendf(uint8_t *data, uint16_t cap, const char *fmt, ...)
{
    size_t used;
    va_list ap;
    int w;

    if (data == NULL || cap == 0U)
    {
        return;
    }
    used = strlen((const char *)data);
    if (used >= (size_t)cap)
    {
        return;
    }
    va_start(ap, fmt);
    w = vsnprintf((char *)data + used, (size_t)cap - used, fmt, ap);
    va_end(ap);
    if (w < 0 || (size_t)w >= (size_t)cap - used)
    {
        ESP_LOGW(TAG, "report append truncated (cap=%u)", (unsigned)cap);
    }
}

/*
*********************************************************************************************************
*    函 数 名: cb_fault_is_sep
*    功能说明: 故障码分隔符判定（对齐 T113 iv_fault.c）
*    形    参: c : 字符
*    返 回 值: true=分隔符；false=非分隔符
*********************************************************************************************************
*/
static bool cb_fault_is_sep(char c)
{
    return (c == ',' || c == ';' || c == ' ' || c == '\t' || c == '\r' || c == '\n');
}

/*
*********************************************************************************************************
*    函 数 名: cb_hex_val
*    功能说明: 十六进制字符转数值
*    形    参: c : 字符
*    返 回 值: 0~15；-1 表示非十六进制字符
*********************************************************************************************************
*/
static int cb_hex_val(char c)
{
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

/*
*********************************************************************************************************
*    函 数 名: cb_token_is_count
*    功能说明: 判断是否为纯数字的数量前缀 token（长度 <= 3，故障码恒为 8 位十六进制不会误判）
*    形    参: t : token 起始
*              n : token 长度
*    返 回 值: true=数量；false=非数量
*********************************************************************************************************
*/
static bool cb_token_is_count(const char *t, size_t n)
{
    size_t i;

    if (n == 0U || n > 3U)
    {
        return false;
    }
    for (i = 0; i < n; i++)
    {
        if (t[i] < '0' || t[i] > '9')
        {
            return false;
        }
    }
    return true;
}

/*
*********************************************************************************************************
*    函 数 名: cb_token_code
*    功能说明: 解析一个十六进制故障码 token（可带 0x 前缀，1~8 位，整段必须吃完）
*    形    参: t   : token 起始
*              n   : token 长度
*              out : 输出码值
*    返 回 值: true=合法；false=非法
*********************************************************************************************************
*/
static bool cb_token_code(const char *t, size_t n, uint32_t *out)
{
    size_t i = 0;
    uint32_t v = 0;

    if (n >= 2U && t[0] == '0' && (t[1] == 'x' || t[1] == 'X'))
    {
        i = 2;
    }
    if (i >= n || n - i > 8U)
    {
        return false;
    }
    for (; i < n; i++)
    {
        int h = cb_hex_val(t[i]);

        if (h < 0)
        {
            return false;
        }
        v = (v << 4) | (uint32_t)h;
    }
    *out = v;
    return true;
}

/*
*********************************************************************************************************
*    函 数 名: cb_fault_insert
*    功能说明: 故障码去重插入并保持升序（保证同一组故障每次拼出的串一致）
*    形    参: codes : 码表
*              cnt   : 当前条数
*              max   : 表容量
*              code  : 待加入码值
*    返 回 值: 无
*********************************************************************************************************
*/
static void cb_fault_insert(uint32_t *codes, uint32_t *cnt, uint32_t max, uint32_t code)
{
    uint32_t i, j;

    for (i = 0; i < *cnt; i++)
    {
        if (codes[i] == code)
        {
            return;
        }
    }
    if (*cnt >= max)
    {
        return;
    }
    for (j = *cnt; j > 0U && codes[j - 1U] > code; j--)
    {
        codes[j] = codes[j - 1U];
    }
    codes[j] = code;
    (*cnt)++;
}

/*
*********************************************************************************************************
*    函 数 名: cb_collect_codes
*    功能说明: 解析 ERR 串并去重升序收集（支持 ERR= 前缀与数量前缀）；
*              board_filter=true 时只采信 0x1 电量/0x3 传感器类（网络码以本机判定为准，对齐 T113）
*    形    参: s            : ERR 原串（可含 ERR= 前缀）
*              codes        : 码表
*              cnt          : 当前条数（原地累加）
*              max_codes    : 码表容量
*              board_filter : 是否只保留 0x1/0x3 类码
*    返 回 值: 无
*********************************************************************************************************
*/
static void cb_collect_codes(const char *s, uint32_t *codes, uint32_t *cnt,
                             uint32_t max_codes, bool board_filter)
{
    bool first = true;

    if (s == NULL)
    {
        return;
    }
    if ((s[0] == 'E' || s[0] == 'e') &&
        (s[1] == 'R' || s[1] == 'r') &&
        (s[2] == 'R' || s[2] == 'r') && s[3] == '=')
    {
        s += 4;
    }
    while (*s != '\0')
    {
        const char *t;
        size_t n;
        uint32_t code = 0;

        while (*s != '\0' && cb_fault_is_sep(*s))
        {
            s++;
        }
        if (*s == '\0')
        {
            break;
        }
        t = s;
        while (*s != '\0' && !cb_fault_is_sep(*s))
        {
            s++;
        }
        n = (size_t)(s - t);

        if (first)
        {
            first = false;
            if (cb_token_is_count(t, n))
            {
                continue;
            }
        }
        if (!cb_token_code(t, n, &code))
        {
            continue;
        }
        if (board_filter)
        {
            uint32_t type = (code >> 28) & 0xFU;

            if (type != 1U && type != 3U)
            {
                continue;
            }
        }
        cb_fault_insert(codes, cnt, max_codes, code);
    }
}

/*
*********************************************************************************************************
*    函 数 名: cb_format_err_value
*    功能说明: 纯计算生成合并后的 ERR 值串（不改 err_sent 状态），供组帧与边沿判据共用
*    形    参: out : 输出缓冲
*              cap : 缓冲容量
*    返 回 值: 无
*********************************************************************************************************
*/
static void cb_format_err_value(char *out, uint16_t cap)
{
    ctrl_board_status_t st;
    uint32_t codes[CB_FAULT_MAX * 2U];
    uint32_t cnt = 0;
    uint8_t local_err[320] = {0};
    uint16_t n = 0;
    uint32_t i;

    if (out == NULL || cap == 0U)
    {
        return;
    }
    out[0] = '\0';
    if (ctrl_board_snapshot(&st) && st.valid.ERR)
    {
        cb_collect_codes(st.data.ERR, codes, &cnt, CB_FAULT_MAX * 2U, true);
    }
    (void)Error_Get_Codesbuf(local_err, sizeof(local_err));
    cb_collect_codes((const char *)local_err, codes, &cnt, CB_FAULT_MAX * 2U, false);

    n = (uint16_t)snprintf(out, cap, "%u", (unsigned)cnt);
    for (i = 0; i < cnt; i++)
    {
        int w;

        if ((size_t)n >= (size_t)cap)
        {
            break;
        }
        w = snprintf(out + n, (size_t)cap - n, ",%08X", (unsigned)codes[i]);
        if (w < 0 || (size_t)w >= (size_t)cap - n)
        {
            break;
        }
        n = (uint16_t)(n + (uint16_t)w);
    }
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_board_build_err
*    功能说明: 生成合并后的 ERR 值串（N,code1,... 或 0；不含 ERR= 前缀与分号），
*              控制板 0x1/0x3 码与本机 Error_Get_Codesbuf 故障码并集去重升序（对齐 T113 iv_fault_format），
*              并记录为已上报 ERR 基线（对齐 T113 rep_send_report 更新 err_sent）
*    形    参: out : 输出缓冲
*              cap : 缓冲容量
*    返 回 值: 无
*********************************************************************************************************
*/
void ctrl_board_build_err(char *out, uint16_t cap)
{
    if (out == NULL || cap == 0U)
    {
        return;
    }
    cb_format_err_value(out, cap);
    /* 任何正常上报组帧都视为携带了当前 ERR（对齐 T113 rep_send_report 更新 err_sent） */
    taskENTER_CRITICAL(&s_cb_lock);
    snprintf(s_cb.err_sent, sizeof(s_cb.err_sent), "%s", out);
    taskEXIT_CRITICAL(&s_cb_lock);
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_board_append_report
*    功能说明: 按 T113 iv_report_build_seg 口径从控制板镜像直读并追加固定字段：
*              V A APOWER AKW H T P DS RELAY CHV CHA POWER ELEC。
*              字段名恒发：取到值填数、取不到留空（V=;、RELAY=,,;），不伪造 0；
*              CSQ / LAT / LNG / ERR 由 com.c 组帧按序拼接（无 MIU / WATER 键）。
*    形    参: data : 上报缓冲（NUL 结尾）
*              cap  : 缓冲容量
*    返 回 值: 无
*********************************************************************************************************
*/
void ctrl_board_append_report(uint8_t *data, uint16_t cap)
{
    ctrl_board_status_t st = {0};
    bool ok;

    if (data == NULL || cap == 0U)
    {
        return;
    }
    ok = ctrl_board_snapshot(&st);

    cb_appendf(data, cap, (ok && st.valid.V) ? "V=%.2f;" : "V=;", (double)st.data.V);
    cb_appendf(data, cap, (ok && st.valid.A) ? "A=%.2f;" : "A=;", (double)st.data.A);
    cb_appendf(data, cap, (ok && st.data.APOWER[0] != '\0') ? "APOWER=%s;" : "APOWER=;",
               (ok) ? st.data.APOWER : "");
    cb_appendf(data, cap, (ok && st.data.AKW[0] != '\0') ? "AKW=%s;" : "AKW=;",
               (ok) ? st.data.AKW : "");
    cb_appendf(data, cap, (ok && st.valid.H) ? "H=%.2f;" : "H=;", (double)st.data.H);
    cb_appendf(data, cap, (ok && st.valid.T) ? "T=%.2f;" : "T=;", (double)st.data.T);
    cb_appendf(data, cap, (ok && st.valid.P) ? "P=%ld;" : "P=;", (long)st.data.P);
    cb_appendf(data, cap, (ok && st.valid.DS) ? "DS=%ld;" : "DS=;", (long)st.data.DS);

    if (ok && st.valid.RELAY)
    {
        cb_appendf(data, cap, "RELAY=%ld,%ld,%ld;",
                   (long)st.data.RELAY[0], (long)st.data.RELAY[1], (long)st.data.RELAY[2]);
    }
    else
    {
        cb_appendf(data, cap, "RELAY=,,;");
    }

    if (ok && st.valid.CHV)
    {
        cb_appendf(data, cap, "CHV=%.2f,%.2f,%.2f;",
                   (double)st.data.CHV[0], (double)st.data.CHV[1], (double)st.data.CHV[2]);
    }
    else
    {
        cb_appendf(data, cap, "CHV=,,;");
    }

    if (ok && st.valid.CHA)
    {
        cb_appendf(data, cap, "CHA=%.2f,%.2f,%.2f;",
                   (double)st.data.CHA[0], (double)st.data.CHA[1], (double)st.data.CHA[2]);
    }
    else
    {
        cb_appendf(data, cap, "CHA=,,;");
    }

    if (ok && st.valid.POWER)
    {
        cb_appendf(data, cap, "POWER=%.2f,%.2f,%.2f;",
                   (double)st.data.POWER[0], (double)st.data.POWER[1], (double)st.data.POWER[2]);
    }
    else
    {
        cb_appendf(data, cap, "POWER=,,;");
    }

    if (ok && st.valid.ELEC)
    {
        cb_appendf(data, cap, "ELEC=%.2f,%.2f,%.2f;",
                   (double)st.data.ELEC[0], (double)st.data.ELEC[1], (double)st.data.ELEC[2]);
    }
    else
    {
        cb_appendf(data, cap, "ELEC=,,;");
    }
}

/* ============================ 通信任务 ============================ */

/*
*********************************************************************************************************
*    函 数 名: ctrl_board_task
*    功能说明: 控制板通信任务：收帧、事务超时重传、外部命令发送、0xE1 周期轮询与上报触发
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void ctrl_board_task(void *arg)
{
    cb_cmd_msg_t cmd_msg;
    static const uint8_t zero = 0x00U;
    uint32_t now;

    (void)arg;
    ctrl_board_init();
    s_cb.next_poll = (uint32_t)(esp_timer_get_time() / 1000);
    ESP_LOGI(TAG, "ctrl_board task started (poll=%lums, uart=UART2 %ldbps)",
             (unsigned long)CB_POLL_MS, (unsigned long)CTRL_UART_BAUD_RATE);

    while (1)
    {
        vTaskDelay(pdMS_TO_TICKS(CB_TASK_PERIOD_MS));
        now = (uint32_t)(esp_timer_get_time() / 1000);

        /* 1. 抽干串口接收并成帧 */
        cb_uart_drain(now);
        /* 2. 半截帧超时与事务重传 */
        cb_txn_tick(now);

        /* 3. 外部下行命令（0xF1 阈值 / 0xD1 电源 / 0xD2 重启） */
        if (s_cb.cmd_q != NULL && xQueueReceive(s_cb.cmd_q, &cmd_msg, 0) == pdTRUE)
        {
            int rc = cb_txn_send(cmd_msg.cmd, cmd_msg.data, cmd_msg.len);

            if (cmd_msg.cmd == CB_CMD_POWER)
            {
                /* cb_txn_send 已在任务内同步完成，txn[].active 已置位（或未发出失败）后再释放预约位 */
                taskENTER_CRITICAL(&s_cb_lock);
                s_cb.power_queued = 0U;
                taskEXIT_CRITICAL(&s_cb_lock);
            }
            if (rc != 0)
            {
                ESP_LOGW(TAG, "cmd 0x%02X txn send failed rc=%d", (unsigned)cmd_msg.cmd, rc);
            }
        }

        /* 4. 0xE1 轮询（自由运行节拍；等待全量补报时若同 cmd 在飞则按重试间隔续催） */
        if ((int32_t)(now - s_cb.next_poll) >= 0)
        {
            int rc;

            s_cb.next_poll += CB_POLL_MS;
            if ((int32_t)(now - s_cb.next_poll) >= 0)
            {
                s_cb.next_poll = now + CB_POLL_MS;
            }
            rc = cb_txn_send(CB_CMD_QUERY, &zero, 1U);
            if (rc != 0 && s_cb.want_report)
            {
                s_cb.next_poll = now + CB_POLL_RETRY_MS;
            }
            ESP_LOGI(TAG, "poll: link=%u polls=%lu ok=%lu timeout=%lu frames=%lu events=%lu crc=%lu tail=%lu long=%lu noise=%lu rx=%lu tx=%lu",
                     (unsigned)s_cb.link_up, (unsigned long)s_cb.polls, (unsigned long)s_cb.poll_ok,
                     (unsigned long)s_cb.poll_timeout, (unsigned long)s_cb.frames,
                     (unsigned long)s_cb.events, (unsigned long)s_cb.crc_err,
                     (unsigned long)s_cb.tail_err, (unsigned long)s_cb.too_long,
                     (unsigned long)s_cb.noise, (unsigned long)s_cb.rx_bytes,
                     (unsigned long)s_cb.tx_bytes);
        }

        /* 5. 故障集合变化（发生/恢复）立即补一帧，1s 地板防抖（对齐 T113 ERR 边沿判据） */
        {
            char cur_err[CB_FAULT_STR_MAX];
            char prev_err[CB_ERR_MAX];

            cb_format_err_value(cur_err, sizeof(cur_err));
            taskENTER_CRITICAL(&s_cb_lock);
            snprintf(prev_err, sizeof(prev_err), "%s", s_cb.err_sent);
            taskEXIT_CRITICAL(&s_cb_lock);
            if (strcmp(prev_err, cur_err) != 0 && (int32_t)(now - s_cb.err_edge_ms) >= 0)
            {
                ESP_LOGI(TAG, "fault set changed (%s -> %s), report now", prev_err, cur_err);
                s_cb.err_edge_ms = now + CB_ERR_EDGE_MS;
                if (!s_cb.want_report)
                {
                    /* 无待刷新的全量时直接补报；若正在等 want_report 的全量则由全量到达后统一补一帧 */
                    s_cb.report_pending = true;
                }
            }
        }

        /* 6. 上报触发（正常上报走 com_report_normally_function 全量装配） */
        if (s_cb.report_pending)
        {
            s_cb.report_pending = false;
            app_report_information_immediately(0);
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: ctrl_board_task_create
*    功能说明: 创建控制板通信任务（由 start_task_main 调用）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void ctrl_board_task_create(void)
{
    BaseType_t ret;

    ctrl_board_init();
    ret = xTaskCreate(ctrl_board_task, "ctrl_board", 6144, NULL, 8, NULL);
    if (ret != pdPASS)
    {
        ESP_LOGE(TAG, "task create failed (%d)", (int)ret);
    }
}
/*
*********************************************************************************************************
*    函 数 名: ctrl_board_reset_diag
*    功能说明: 重置成帧器、在飞事务与统计计数，便于切换波特率/极性后重新观测链路
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void ctrl_board_reset_diag(void)
{
    taskENTER_CRITICAL(&s_cb_lock);
    cb_framer_goto_search(&s_cb.framer);
    memset(s_cb.txn, 0, sizeof(s_cb.txn));
    s_cb.frames = 0;
    s_cb.crc_err = 0;
    s_cb.tail_err = 0;
    s_cb.too_long = 0;
    s_cb.noise = 0;
    s_cb.polls = 0;
    s_cb.poll_ok = 0;
    s_cb.poll_timeout = 0;
    s_cb.events = 0;
    s_cb.rx_bytes = 0;
    s_cb.tx_bytes = 0;
    s_cb.link_up = 0;
    s_cb.want_report = false;
    snprintf(s_cb.err_sent, sizeof(s_cb.err_sent), "0");
    s_cb.next_poll = (uint32_t)(esp_timer_get_time() / 1000);
    taskEXIT_CRITICAL(&s_cb_lock);
}

/******************************************  (END OF FILE)  **********************************************/
