/*
*********************************************************************************************************
*    函 数 名: 4G 内网穿透隧道客户端(摄像机 Web 页面透传)
*    功能说明: cam_tunnel.c
*    形    参: V2.10
*    返 回 值: 隧道任务: 设备经 4G RNDIS 常驻连接隧道服务器, 把 PC 助手的 raw 连接透传到目标摄像机/本机 web
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.9    2026-12-08   zb/zh    删除测速接口声明
*        V1.10   2026-12-26   --       ESP32-P4 适配：当前 4G 走 ML353 AT Socket(MIP)，不走 USB ECM 网卡，
*                                      隧道任务在 configUSE_ECM_COMM=0 下默认不创建；保留完整接口与状态机供调用
*        V1.11   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h
*        V2.3    2026-12-31   --       按 GD32 通用版 V2.2 方案完整移植并提速：
*                                      1) 纯净 B 四层 raw 透传：sid bit15=raw、bit12~14=目标通道 0~6、bit0~11=流序号；
*                                         AUTH=token|6位设备ID，CAPS/CAPS_ACK 协商后摄像机->服务器方向发 DATA_Z 压缩帧，
*                                         不可压缩流(视频)按路自动旁路；6 路并发；失败只回 CLOSE 不发 HTTP 错误页
*                                      2) ESP 实现：lwIP BSD socket + select 单任务事件循环(替代 netconn+改 pcb 窗口)；
*                                         隧道 socket SO_BINDTODEVICE 绑 RNDIS 网卡(en2)，目标 socket 绑有线网口实现名；
*                                         关闭 Nagle、txq 16KB、压缩状态 td_t 放 PSRAM(约 130KB)
*        V2.8    2027-01-01   --       保留 V2.3 建链与槽位策略，恢复首包优先、六路轮转、片内压缩和测速
*                                      不可压缩流逐步延长旁路，队列放 PSRAM，预留内部内存给 USB 等驱动
*        V2.9    2027-01-01   --       增加隧道分段字节计数、TCP 窗口和 ACK 快照
*                                      独立测速使用本机通道的临时回环流，不重复登录设备端口
*        V2.10   2027-01-01   --       link_open 建链目标有效后把 lk->tgt 同步进内存参数 mode（仅内存不写 NVS），
*                                      使 Web「转发目标」自动跟随 PC 助手所选通道，服务器与握手协议不变
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"
#include "cam_tunnel.h"
#include "ml353_rndis.h"
#include "tun_deflate.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>

#define TAG                         "cam_tunnel"

/* ---------------- 协议常量(GD32 通用版 V2.2 一致) ---------------- */
#define FRAME_AUTH                  1       /* 设备 -> 服务器: "token|6位设备ID" */
#define FRAME_OPEN                  2       /* 服务器 -> 设备: 新建一路 raw 流 */
#define FRAME_DATA                  3       /* 双向: 裸字节 */
#define FRAME_CLOSE                 4       /* 双向: 关闭一路 */
#define FRAME_PING                  5       /* 服务器 -> 设备: 保活(15s) */
#define FRAME_PONG                  6       /* 设备 -> 服务器 */
#define FRAME_DATA_Z                7       /* 设备 -> 服务器: raw_len(2)+adler32(4)+原始 deflate */
#define FRAME_CAPS                  8       /* 设备 -> 服务器: "Z1" 声明支持上行压缩 */
#define FRAME_CAPS_ACK              9       /* 服务器 -> 设备: "Z1" 同意 / "Z0" 或其它保持明文 */

#define TUN_HDR_LEN                 5
#define TUN_PAYLOAD_MAX             4096    /* 服务器单帧最大 payload */
#define TUN_TXQ_SIZE                32768   /* PSRAM 发送环形缓冲，始终空出一个字节 */
#define TUN_CTRL_RESERVE            ((CAM_TUNNEL_MAX_STREAMS + 1u) * TUN_HDR_LEN)
#define TUN_LINK_BUDGET             2u      /* 每轮每路最多读取两块，含优先发送的首块 */
#define TUN_CHUNK                   2048    /* 摄像机 -> 服务器, 单帧最大字节数(= TD_IN_MAX) */
#define TUN_RX_SEG_MAX              4096    /* 单次从隧道 socket recv 的最大字节数 */
#define TUN_RX_BUF_SIZE             (TUN_HDR_LEN + TUN_PAYLOAD_MAX + TUN_RX_SEG_MAX)
#define TUN_WBUF_SIZE               (TUN_PAYLOAD_MAX + 16)  /* 浏览器 -> 摄像机 暂存区(容纳一整帧) */

/* ---------------- 超时 / 重试参数(与 GD32 通用版一致) ---------------- */
#define TUN_CONNECT_MS              10000   /* 连接隧道服务器超时 */
#define TUN_LINK_CONNECT_MS         5000    /* 连接单个目标超时 */
#define TUN_RAW_IDLE_MS             300000  /* raw 流空闲超时: 5 分钟无字节才关(插件可能连上暂不取流) */
#define TUN_HALF_OPEN_MS            45000   /* 隧道这么久收不到任何字节(服务器 15s 一次 PING)判定半开 */
#define TUN_AUTH_FAIL_MS            3000    /* 连上后这么快被服务器断开: 视为令牌错误 */
#define TUN_RETRY_MS                5000    /* 连接失败后的重试间隔 */
#define TUN_RETRY_SLOW_MS           30000   /* 连续失败后的重试间隔 */
#define TUN_RETRY_SLOW_NUM          5
#define TUN_POLL_MS                 5       /* 事件等待超时(毫秒), 实际有事件立即唤醒 */
#define TUN_FLUSH_ROUNDS            16      /* 单次清队列的 send 上限 */
#define TUN_TX_STALL_MS             20000   /* 发送缓冲这么久没有任何进展: 判定堵死, 重建隧道 */
#define TUN_RX_STALL_MS             10000   /* 接收缓冲残留半个帧这么久: 判定字节流失步, 重建隧道 */
#define TUN_LOG_MS                  60000   /* 周期 alive 日志间隔 */
#define TUN_SID_TGT_MAX             CAM_TUNNEL_CAM_MAX

/* ---------------- 发送方向压缩(CAPS/CAPS_ACK + DATA_Z) ---------------- */
#define TUN_TX_COMPRESS             1       /* 1: 连上后发 CAPS "Z1" 协商, 服务器同意才启用 DATA_Z */
#define TUN_LZ_MIN_CHUNK            64      /* 小于 64B 不压(帧开销比省下的多) */
#define TUN_LZ_PROBE_BYTES          8192u   /* 每路压缩探测窗口 */
#define TUN_LZ_BAD_PCT              85u     /* 压缩后超过输入 85% 判为不可压(视频流) */
#define TUN_LZ_RAW_RUN              114688u /* 判为不可压后, 这么多字节原样发, 之后重新探测 */
#define TUN_LZ_MAX_SHIFT            3u      /* 连续不可压缩：112、224、448、896 KiB 后再探测 */
#define TUN_INTERNAL_RESERVE        (64u * 1024u) /* 分配压缩器前预留片内空间 */
#define TUN_LZ_PRE_MAX              (TUN_HDR_LEN + 6u + TD_OUT_MAX)

#if (TUN_CHUNK > TD_IN_MAX)
#error "TUN_CHUNK must not exceed TD_IN_MAX (tun_deflate.h)"
#endif

/* ---------------- 每路连接状态 ---------------- */
#define LS_DIAG                     4       /* 本机串口测试回环，不转到 Web */
#define LS_CONNECTING               1       /* 正在连接目标 */
#define LS_CONNECTED                2       /* 目标已连接 */
#define LS_CLOSING                  3       /* 等待发送 CLOSE 帧后释放 */

typedef struct
{
    int      fd;              /* 到目标的 socket, -1 表示无 socket */
    uint16_t sid;             /* 隧道流号, 0 表示槽位空闲 */
    uint8_t  st;              /* LS_xxx */
    uint32_t diag_run;        /* 已匹配的回环批次 */
    uint8_t  diag_lane;       /* 1~4 测试连接号 */
    uint8_t  lz_skip_shift;   /* 连续低收益探测的退避等级 */
    uint8_t  reply_pending;   /* 收到请求后优先读一个响应块，不解析 HTTP 内容 */
    uint8_t  tgt;             /* 转发目标序号: 0-本机 web, 1~6-摄像机 1~6 */
    uint8_t  tip[4];          /* 目标 IP */
    uint16_t tport;           /* 目标端口 */
    uint16_t wlen;            /* wbuf 中待写入目标的字节总数 */
    uint16_t woff;            /* wbuf 已写入偏移 */
    uint16_t plen;            /* pbuf 中待转发的本路数据长度 */
    uint16_t poff;            /* pbuf 已转发偏移 */
    uint32_t tick;            /* 最近活动时刻(ms) */
    uint32_t connect_tick;    /* 发起连接的时刻(ms) */
    uint32_t total;           /* 本路已转发(目标 -> 浏览器)字节数 */
    uint32_t lz_in;           /* 压缩探测: 本轮累计输入字节 */
    uint32_t lz_out;          /* 压缩探测: 本轮累计输出字节(含帧开销) */
    uint32_t lz_raw_left;     /* >0: 该路判为不可压缩, 还有这么多字节原样发送, 用完重新探测 */
    uint8_t  wbuf[TUN_WBUF_SIZE];   /* 浏览器 -> 摄像机 待写入数据 */
    uint8_t  pbuf[TUN_CHUNK];       /* 摄像机 -> 隧道 待转发数据(背压暂存) */
} cam_tunnel_link_t;

static EXT_RAM_BSS_ATTR cam_tunnel_link_t s_links[CAM_TUNNEL_MAX_STREAMS];
static uint8_t s_next_link = 0;

/* ---------------- 隧道状态与统计 ---------------- */
static int      s_tfd = -1;                     /* 到服务器的长连接 socket */
static volatile cam_tunnel_state_e s_state = CAM_TUNNEL_ST_OFF;
static volatile uint8_t s_reload = 0;           /* 网页/平台改了参数: 要求断开重连 */
static uint8_t  s_auth_fail = 0;                /* 最近一次断开是否疑似令牌错误 */
static uint8_t  s_pong_pending = 0;             /* 发送缓冲满时挂起的 PONG */
static uint16_t s_pong_sid = 0;
static uint32_t s_connect_tick = 0;
static uint32_t s_auth_tick = 0;
static uint32_t s_last_rx = 0;
static uint32_t s_retry_tick = 0;
static uint32_t s_log_tick = 0;
static uint32_t s_fail_count = 0;
static uint32_t s_blocked = 0;                  /* 纯净 B 恒 0, 保留接口兼容 */
static uint32_t s_bytes = 0;                    /* 累计双向转发字节 */
static tunnel_param_t s_param;
static char     s_auth_payload[80];             /* AUTH 帧 payload: "token|6位设备ID" */

/* 收帧缓冲: 5 字节头 + 最大 payload + 一个读取块, 保证最大帧总能凑齐 */
static EXT_RAM_BSS_ATTR uint8_t s_rx[TUN_RX_BUF_SIZE];
static uint16_t s_rx_len = 0;
static uint8_t  s_rx_blocked = 0;               /* 1: 某路发送缓冲满, s_rx 队首帧暂不能消费 */

/* 发送环形缓冲 */
static EXT_RAM_BSS_ATTR uint8_t s_txq[TUN_TXQ_SIZE];
_Static_assert(TUN_TXQ_SIZE <= UINT16_MAX, "txq indices must fit uint16_t");
_Static_assert(TD_OUT_MAX + 6u <= TUN_PAYLOAD_MAX, "DATA_Z exceeds protocol limit");
static uint16_t s_txh = 0;
static uint16_t s_txt = 0;
static uint32_t s_tx_tick = 0;
static uint32_t s_frame_tick = 0;

/* 整条隧道共用同一压缩历史，随机访问密集，优先放内部 RAM */
static td_t    *s_td = NULL;
static uint8_t  s_lz_buf[TD_OUT_MAX];
static uint8_t  s_lz_on = 0;
static volatile uint8_t s_lz_disable = 0;  /* tun lz 0 禁止协商，重连后生效 */
static uint32_t s_lz_in = 0;
static uint32_t s_lz_out = 0;

/* 诊断: 隧道两个方向字节数与峰值速率 */
static uint32_t s_rx_bytes = 0;
static uint32_t s_tx_bytes = 0;
static uint32_t s_rate_sec_tick = 0;
static uint32_t s_rate_sec_tx = 0;
static uint32_t s_rate_peak_kb = 0;
static uint32_t s_app_bytes = 0;
static uint32_t s_compress_us = 0;
static uint32_t s_send_busy = 0;
static portMUX_TYPE s_rate_lock = portMUX_INITIALIZER_UNLOCKED;
static cam_tunnel_speed_t s_speed;

static void tun_rate_sample(uint32_t now, bool reset);

/* ---------------- 小工具 ---------------- */

/*
*********************************************************************************************************
*    函 数 名: tun_now
*    功能说明: 单调毫秒计时(esp_timer 微秒 / 1000)
*    形    参: 无
*    返 回 值: 毫秒计数(32 位回绕由差值运算处理)
*********************************************************************************************************
*/
static uint32_t tun_now(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

/*
*********************************************************************************************************
*    函 数 名: sock_set_nonblock
*    功能说明: 把 socket 设为非阻塞
*    形    参: fd - socket
*    返 回 值: 无
*********************************************************************************************************
*/
static void sock_set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);

    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

/*
*********************************************************************************************************
*    函 数 名: sock_set_nodelay
*    功能说明: 关闭 Nagle(小包/尾包不等待确认, 降低视频与控制指令延迟)
*    形    参: fd - socket
*    返 回 值: 无
*********************************************************************************************************
*/
static void sock_set_nodelay(int fd)
{
    int on = 1;

    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
}

/*
*********************************************************************************************************
*    函 数 名: sock_bind_iface
*    功能说明: 把 socket 绑定到指定 lwIP 网卡(SO_BINDTODEVICE)
*    形    参: fd - socket  ifname - lwIP 网卡实现名(如 "en2")
*    返 回 值: 0 成功, 其它失败
*********************************************************************************************************
*/
static int sock_bind_iface(int fd, const char *ifname)
{
    struct ifreq ifr;

    memset(&ifr, 0, sizeof(ifr));
    (void)snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
    return setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &ifr, sizeof(ifr));
}

/*
*********************************************************************************************************
*    函 数 名: sock_connect_done
*    功能说明: 查询非阻塞 connect 是否完成(select 可写 + SO_ERROR)
*    形    参: fd - socket  err - 完成时的错误码(0 表示连上)
*    返 回 值: 1 已完成  0 仍在连接
*********************************************************************************************************
*/
static uint8_t sock_connect_done(int fd, int *err)
{
    fd_set wfds;
    fd_set efds;
    struct timeval tv;
    int r;
    int so = 0;
    socklen_t slen = sizeof(so);

    FD_ZERO(&wfds);
    FD_SET(fd, &wfds);
    FD_ZERO(&efds);
    FD_SET(fd, &efds);      /* 连接失败时 lwIP 置 errevent(异常集) 而不置 sendevent, 两个都要等 */
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    r = select(fd + 1, NULL, &wfds, &efds, &tv);
    if (r == 0) {
        return 0;
    }
    if (r < 0) {
        if (errno == EINTR) {
            return 0;
        }
        *err = errno;
        return 1;
    }
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so, &slen) != 0) {
        so = errno;
    }
    *err = so;
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: txq_count / txq_free / txq_put
*    功能说明: 隧道发送环形缓冲的占用量、剩余量与写入
*    形    参: 见参数
*    返 回 值: txq_count/txq_free 返回字节数; txq_put 无
*********************************************************************************************************
*/
static uint16_t txq_count(void)
{
    return (uint16_t)((s_txh - s_txt + TUN_TXQ_SIZE) % TUN_TXQ_SIZE);
}

/* 计算剩余可用字节，始终留一个字节区分空和满。 */
static uint16_t txq_free(void)
{
    return (uint16_t)(TUN_TXQ_SIZE - 1 - txq_count());
}

/* 调用前已确认容量，跨环尾时分成两段复制。 */
static void txq_put(const uint8_t *d, uint16_t len)
{
    uint16_t first = (uint16_t)(TUN_TXQ_SIZE - s_txh);

    if (first > len) {
        first = len;
    }
    memcpy(&s_txq[s_txh], d, first);
    if (len > first) {
        memcpy(s_txq, d + first, len - first);
    }
    s_txh = (uint16_t)((s_txh + len) % TUN_TXQ_SIZE);
}

/*
*********************************************************************************************************
*    函 数 名: tun_frame_pre
*    功能说明: 把一帧排进发送缓冲, payload 前可再带一段固定前缀(DATA_Z 用: raw_len+adler32)
*    形    参: type/sid - 帧类型与流号  pre/prelen - 前缀(可为空)  payload/len - 数据
*    返 回 值: 0 成功  -1 缓冲放不下/参数非法/隧道未连接
*********************************************************************************************************
*/
static int tun_frame_pre(uint8_t type, uint16_t sid, const uint8_t *pre, uint16_t prelen,
                         const uint8_t *payload, uint16_t len)
{
    uint8_t hdr[TUN_HDR_LEN];

    if (s_tfd < 0) {
        return -1;
    }
    if ((uint32_t)len + prelen > TUN_PAYLOAD_MAX) {
        return -1;
    }
    if (txq_free() < (uint16_t)(TUN_HDR_LEN + prelen + len)) {
        return -1;
    }
    hdr[0] = type;
    hdr[1] = (uint8_t)(sid >> 8);
    hdr[2] = (uint8_t)(sid & 0xFF);
    hdr[3] = (uint8_t)((len + prelen) >> 8);
    hdr[4] = (uint8_t)((len + prelen) & 0xFF);
    txq_put(hdr, TUN_HDR_LEN);
    if ((prelen > 0) && (pre != NULL)) {
        txq_put(pre, prelen);
    }
    if ((len > 0) && (payload != NULL)) {
        txq_put(payload, len);
    }
    s_bytes += (uint32_t)(TUN_HDR_LEN + prelen + len);
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: tun_frame
*    功能说明: 把一帧排进发送缓冲(无前缀)
*    形    参: type/sid/payload/len
*    返 回 值: 0 成功  -1 失败
*********************************************************************************************************
*/
static int tun_frame(uint8_t type, uint16_t sid, const uint8_t *payload, uint16_t len)
{
    return tun_frame_pre(type, sid, NULL, 0, payload, len);
}

/*
*********************************************************************************************************
*    函 数 名: tun_flush
*    功能说明: 把发送缓冲里的数据尽量写进隧道 socket(非阻塞, 写不完下一轮继续)
*    形    参: 无
*    返 回 值: 0 正常(含暂时写不进)  -1 隧道已断
*********************************************************************************************************
*/
static int tun_flush(void)
{
    uint8_t round;

    if ((s_tfd < 0) || (txq_count() == 0)) {
        s_tx_tick = tun_now();
        return 0;
    }
    for (round = 0; (round < TUN_FLUSH_ROUNDS) && (s_txt != s_txh); round++) {
        uint16_t n = (s_txt < s_txh) ? (uint16_t)(s_txh - s_txt)
                                     : (uint16_t)(TUN_TXQ_SIZE - s_txt);
        ssize_t w;

        if (n > 4096) {
            n = 4096;
        }
        w = send(s_tfd, &s_txq[s_txt], n, 0);
        if (w > 0) {
            s_txt = (uint16_t)((s_txt + (uint16_t)w) % TUN_TXQ_SIZE);
            s_tx_bytes += (uint32_t)w;
            s_tx_tick = tun_now();
        } else if (w == 0) {
            break;
        } else if ((errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == EINTR) ||
                   (errno == ENOBUFS)) {
            s_send_busy++;
            break;
        } else {
            return -1;
        }
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: tun_target_get
*    功能说明: 取第 tgt 个转发目标的 IP 与端口
*    形    参: tgt - 目标序号  ip[4]/port - 结果
*    返 回 值: 1 目标有效  0 该序号未配置/非法
*********************************************************************************************************
*/
static uint8_t tun_target_get(uint8_t tgt, uint8_t ip[4], uint16_t *port)
{
    if (tgt == 0) {
        ip[0] = 127;
        ip[1] = 0;
        ip[2] = 0;
        ip[3] = 1;
        *port = 80;
        return 1;
    }
    if (tgt > TUN_SID_TGT_MAX) {
        return 0;
    }
    if (app_get_camera_function(ip, (uint8_t)(tgt - 1)) != 0) {
        return 0;
    }
    if ((ip[0] == 0) && (ip[1] == 0) && (ip[2] == 0) && (ip[3] == 0)) {
        return 0;
    }
    *port = (uint16_t)app_get_camera_port_function((uint8_t)(tgt - 1));
    if (*port == 0) {
        *port = 80;
    }
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: cam_net_state
*    功能说明: 取第 idx 台摄像机(0 起)的网络状态: 直接读程序已有的检测结果, 不自行探测
*    形    参: idx - 摄像机序号 0~5
*    返 回 值: CAM_TUNNEL_CAM_UNKNOWN-未配置 / CAM_TUNNEL_CAM_OK-网络正常 / CAM_TUNNEL_CAM_FAIL-网络故障
*********************************************************************************************************
*/
static uint8_t cam_net_state(uint8_t idx)
{
    uint8_t ip[4] = {0};
    uint8_t st;

    if (idx >= CAM_TUNNEL_CAM_MAX) {
        return CAM_TUNNEL_CAM_UNKNOWN;
    }
    if (app_get_camera_function(ip, idx) != 0) {
        return CAM_TUNNEL_CAM_UNKNOWN;
    }
    if ((ip[0] == 0) && (ip[1] == 0) && (ip[2] == 0) && (ip[3] == 0)) {
        return CAM_TUNNEL_CAM_UNKNOWN;
    }
    if (eth_get_network_cable_status() == 0) {
        return CAM_TUNNEL_CAM_FAIL;
    }
    st = det_get_camera_status(idx);
    if (st == NET_STATUS_NORMAL) {
        return CAM_TUNNEL_CAM_OK;
    }
    if (st == NET_STATUS_FAULT) {
        return CAM_TUNNEL_CAM_FAIL;
    }
    return CAM_TUNNEL_CAM_UNKNOWN;      /* 尚未探测过: 仍允许尝试连接 */
}

/*
*********************************************************************************************************
*    函 数 名: link_bind_wired
*    功能说明: 把目标 socket 限定从有线网口发出(SO_BINDTODEVICE 绑有线 netif 实现名)
*    形    参: fd - 已创建的 socket
*    返 回 值: 1 成功  0 有线口未就绪或绑定失败
*********************************************************************************************************
*/
static uint8_t link_bind_wired(int fd)
{
    esp_netif_t *eth = ethernet_get_netif();
    char ifname[16];

    if (eth == NULL) {
        return 0;
    }
    if (!esp_netif_is_netif_up(eth)) {
        return 0;
    }
    memset(ifname, 0, sizeof(ifname));
    if ((esp_netif_get_netif_impl_name(eth, ifname) != ESP_OK) || (ifname[0] == '\0')) {
        return 0;
    }
    if (sock_bind_iface(fd, ifname) != 0) {
        ESP_LOGW(TAG, "bind wired netif %s failed errno=%d", ifname, errno);
        return 0;
    }
    return 1;
}

/* ---------------- 每路连接 ---------------- */

/*
*********************************************************************************************************
*    函 数 名: link_find
*    功能说明: 按流号查找在用的连接槽
*    形    参: sid - 隧道流号
*    返 回 值: 连接指针 / NULL
*********************************************************************************************************
*/
static cam_tunnel_link_t *link_find(uint16_t sid)
{
    uint8_t i;

    if (sid == 0) {
        return NULL;
    }
    for (i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++) {
        if (s_links[i].sid == sid) {
            return &s_links[i];
        }
    }
    return NULL;
}

/*
*********************************************************************************************************
*    函 数 名: link_release
*    功能说明: 立即释放一路连接(关闭 socket 并清空槽位)
*    形    参: lk - 连接
*    返 回 值: 无
*********************************************************************************************************
*/
static void link_release(cam_tunnel_link_t *lk)
{
    if (lk == NULL) {
        return;
    }
    if (lk->fd >= 0) {
        (void)close(lk->fd);
    }
    memset(lk, 0, sizeof(*lk));
    lk->fd = -1;
}

/*
*********************************************************************************************************
*    函 数 名: link_abort
*    功能说明: 关闭目标 socket 并进入收尾态(下一轮发 CLOSE 帧后释放)
*    形    参: lk - 连接
*    返 回 值: 无
*********************************************************************************************************
*/
static void link_abort(cam_tunnel_link_t *lk)
{
    if (lk->fd >= 0) {
        (void)close(lk->fd);
        lk->fd = -1;
    }
    lk->wlen = 0;
    lk->woff = 0;
    lk->plen = 0;
    lk->poff = 0;
    lk->st = LS_CLOSING;
}

/*
*********************************************************************************************************
*    函 数 名: link_closing_poll
*    功能说明: 收尾: 向服务器发 CLOSE 帧, 排进发送缓冲后释放槽位
*    形    参: lk - 连接
*    返 回 值: 无
*********************************************************************************************************
*/
static void link_closing_poll(cam_tunnel_link_t *lk)
{
    if (s_tfd < 0) {
        link_release(lk);
        return;
    }
    if (tun_frame(FRAME_CLOSE, lk->sid, NULL, 0) == 0) {
        link_release(lk);
    }
}

/*
*********************************************************************************************************
*    函 数 名: link_to_camera
*    功能说明: 把一段浏览器/服务器数据写往目标(未连上或一次写不完时暂存在 wbuf)
*    形    参: lk - 连接  data/len - 数据(一帧, <= TUN_PAYLOAD_MAX)
*    返 回 值: 无
*********************************************************************************************************
*/
static void link_to_camera(cam_tunnel_link_t *lk, const uint8_t *data, uint16_t len)
{
    uint16_t used;
    ssize_t w;

    if ((len == 0) || (lk->st == LS_CLOSING)) {
        return;
    }
    if ((lk->st != LS_CONNECTED) || (lk->wlen > lk->woff)) {
        used = (uint16_t)(lk->wlen - lk->woff);
        if (lk->woff > 0) {
            if (used > 0) {
                memmove(lk->wbuf, &lk->wbuf[lk->woff], used);
            }
            lk->wlen = used;
            lk->woff = 0;
        }
        if ((uint32_t)used + len > sizeof(lk->wbuf)) {
            ESP_LOGW(TAG, "sid=0x%04X to-camera backlog overflow (%u+%u)",
                     (unsigned)lk->sid, (unsigned)used, (unsigned)len);
            link_abort(lk);
            return;
        }
        memcpy(&lk->wbuf[lk->wlen], data, len);
        lk->wlen = (uint16_t)(lk->wlen + len);
        return;
    }
    w = send(lk->fd, data, len, 0);
    if (w < 0) {
        if ((errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == EINTR) || (errno == ENOBUFS)) {
            w = 0;
        } else {
            ESP_LOGW(TAG, "sid=0x%04X send target errno=%d", (unsigned)lk->sid, errno);
            link_abort(lk);
            return;
        }
    }
    if ((uint32_t)w < len) {
        lk->wlen = (uint16_t)(len - w);
        lk->woff = 0;
        memcpy(lk->wbuf, &data[w], lk->wlen);
    }
    lk->tick = tun_now();
}

/*
*********************************************************************************************************
*    函 数 名: link_flush
*    功能说明: 把 wbuf 中暂存的浏览器数据继续写往目标
*    形    参: lk - 连接
*    返 回 值: 无
*********************************************************************************************************
*/
static void link_flush(cam_tunnel_link_t *lk)
{
    ssize_t w;

    if ((lk->st != LS_CONNECTED) || (lk->wlen <= lk->woff)) {
        return;
    }
    w = send(lk->fd, &lk->wbuf[lk->woff], (size_t)(lk->wlen - lk->woff), 0);
    if (w > 0) {
        lk->woff = (uint16_t)(lk->woff + (uint16_t)w);
        if (lk->woff >= lk->wlen) {
            lk->wlen = 0;
            lk->woff = 0;
        }
        lk->tick = tun_now();
    } else if (w < 0) {
        if ((errno != EAGAIN) && (errno != EWOULDBLOCK) && (errno != EINTR) && (errno != ENOBUFS)) {
            ESP_LOGW(TAG, "sid=0x%04X flush target errno=%d", (unsigned)lk->sid, errno);
            link_abort(lk);
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: link_forward
*    功能说明: 把 lk->pbuf 中的目标数据转成 DATA/DATA_Z 帧排进发送缓冲
*    形    参: lk - 连接
*    返 回 值: 1 已全部转完  0 发送缓冲满, 剩余数据等下轮继续
*********************************************************************************************************
*/
static uint8_t link_forward(cam_tunnel_link_t *lk)
{
    while (lk->poff < lk->plen) {
        const uint8_t *p = &lk->pbuf[lk->poff];
        uint16_t n = (uint16_t)(lk->plen - lk->poff);

        if (n > TUN_CHUNK) {
            n = TUN_CHUNK;
        }
        if ((s_lz_on != 0) && (lk->lz_raw_left == 0) && (n >= TUN_LZ_MIN_CHUNK)) {
            uint8_t pre[6];
            uint32_t clen;
            uint32_t adler;

            if (txq_free() < TUN_LZ_PRE_MAX) {
                return 0;               /* 先确认放得下最坏情况的整帧, 再压缩(压缩会推进历史状态, 不能撤回) */
            }
            int64_t started = esp_timer_get_time();
            clen = td_compress(s_td, p, n, s_lz_buf);
            adler = td_adler32(1, p, n);
            s_compress_us += (uint32_t)(esp_timer_get_time() - started);
            pre[0] = (uint8_t)(n >> 8);
            pre[1] = (uint8_t)(n & 0xFF);
            pre[2] = (uint8_t)(adler >> 24);
            pre[3] = (uint8_t)(adler >> 16);
            pre[4] = (uint8_t)(adler >> 8);
            pre[5] = (uint8_t)(adler & 0xFF);
            if (tun_frame_pre(FRAME_DATA_Z, lk->sid, pre, 6, s_lz_buf, (uint16_t)clen) != 0) {
                return 0;
            }
            s_lz_in += n;
            s_lz_out += clen;
            lk->lz_in += n;
            lk->lz_out += clen + TUN_HDR_LEN + 6u;
            if (lk->lz_in >= TUN_LZ_PROBE_BYTES) {
                if ((lk->lz_out * 100u) > (lk->lz_in * TUN_LZ_BAD_PCT)) {
                    lk->lz_raw_left = TUN_LZ_RAW_RUN << lk->lz_skip_shift;
                    if (lk->lz_skip_shift < TUN_LZ_MAX_SHIFT) {
                        lk->lz_skip_shift++;
                    }
                } else {
                    lk->lz_skip_shift = 0;
                }
                lk->lz_in = 0;
                lk->lz_out = 0;
            }
        } else {
            if (tun_frame(FRAME_DATA, lk->sid, p, n) != 0) {
                return 0;
            }
            if (lk->lz_raw_left != 0) {
                lk->lz_raw_left = (lk->lz_raw_left > n) ? (lk->lz_raw_left - n) : 0;
            }
        }
        lk->total += n;
        s_app_bytes += n;
        lk->reply_pending = 0;
        lk->poff = (uint16_t)(lk->poff + n);
    }
    lk->plen = 0;
    lk->poff = 0;
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: link_pump
*    功能说明: 从目标 socket 读数据并转进隧道（budget 限制每轮读取块数）
*    形    参: lk - 连接  now - 当前毫秒  budget - 剩余读取次数
*    返 回 值: 无
*********************************************************************************************************
*/
static void link_pump(cam_tunnel_link_t *lk, uint32_t now, uint8_t budget)
{
    uint8_t rounds;

    for (rounds = 0; (rounds < budget) && (lk->st == LS_CONNECTED); rounds++) {
        uint16_t need;
        ssize_t r;

        if (lk->poff < lk->plen) {
            if (!link_forward(lk)) {
                lk->tick = now;         /* 本机背压, 不算空闲 */
                return;
            }
        }
        need = ((s_lz_on != 0) && (lk->lz_raw_left == 0)) ? (uint16_t)TUN_LZ_PRE_MAX
                                                         : (uint16_t)(TUN_HDR_LEN + TUN_CHUNK);
        if (txq_free() < need + TUN_CTRL_RESERVE) {
            lk->tick = now;
            return;
        }
        r = recv(lk->fd, lk->pbuf, TUN_CHUNK, 0);
        if (r > 0) {
            lk->plen = (uint16_t)r;
            lk->poff = 0;
            lk->tick = now;
            if (!link_forward(lk)) {
                return;
            }
            continue;
        }
        if (r == 0) {
            lk->tick = now;
            link_abort(lk);
            return;
        }
        if ((errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == EINTR)) {
            return;
        }
        ESP_LOGW(TAG, "sid=0x%04X recv target errno=%d", (unsigned)lk->sid, errno);
        link_abort(lk);
        return;
    }
}

/*
*********************************************************************************************************
*    函 数 名: link_poll
*    功能说明: 先处理连接完成、超时、暂存数据续写和收尾，响应由 link_schedule 统一调度
*    形    参: lk - 连接  now - 当前毫秒
*    返 回 值: 无
*********************************************************************************************************
*/
static void link_poll(cam_tunnel_link_t *lk, uint32_t now)
{
    if (lk->sid == 0) {
        return;
    }
    if (lk->st == LS_CLOSING) {
        link_closing_poll(lk);
        return;
    }
    if (lk->st == LS_DIAG) {
        if (now - lk->tick > 40000u) {
            link_abort(lk);
        }
        return;
    }
    if (lk->st == LS_CONNECTING) {
        int err = 0;

        if (!sock_connect_done(lk->fd, &err)) {
            if ((uint32_t)(now - lk->connect_tick) >= TUN_LINK_CONNECT_MS) {
                ESP_LOGW(TAG, "sid=0x%04X target %u connect timeout", (unsigned)lk->sid, (unsigned)lk->tgt);
                link_abort(lk);
            }
            return;
        }
        if (err != 0) {
            ESP_LOGW(TAG, "sid=0x%04X target %u connect fail err=%d",
                     (unsigned)lk->sid, (unsigned)lk->tgt, err);
            link_abort(lk);
            return;
        }
        lk->st = LS_CONNECTED;
        lk->tick = now;
        ESP_LOGI(TAG, "sid=0x%04X target %u connected", (unsigned)lk->sid, (unsigned)lk->tgt);
    }
    if ((uint32_t)(now - lk->tick) >= TUN_RAW_IDLE_MS) {
        ESP_LOGI(TAG, "sid=0x%04X idle %us, close", (unsigned)lk->sid, (unsigned)(TUN_RAW_IDLE_MS / 1000));
        link_abort(lk);
        return;
    }
    link_flush(lk);
}

/*
*********************************************************************************************************
*    函 数 名: link_schedule
*    功能说明: 优先给新请求一个响应块，至少保留一个最大帧给普通轮转。发送队列满时保留游标，
*              下次从最后取得进展的普通连接的下一路开始。压缩和入队严格同序。
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void link_schedule(void)
{
    uint8_t used[CAM_TUNNEL_MAX_STREAMS] = {0};
    uint8_t start = s_next_link;
    uint8_t i;

    for (i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++) {
        uint8_t idx = (uint8_t)((start + i) % CAM_TUNNEL_MAX_STREAMS);
        cam_tunnel_link_t *lk = &s_links[idx];

        if (txq_free() < TUN_CTRL_RESERVE + 2u * TUN_LZ_PRE_MAX) {
            break;
        }
        if (lk->st == LS_CONNECTED && lk->reply_pending) {
            link_pump(lk, tun_now(), 1);
            used[idx] = 1;
        }
    }
    for (i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++) {
        uint8_t idx = (uint8_t)((start + i) % CAM_TUNNEL_MAX_STREAMS);
        cam_tunnel_link_t *lk = &s_links[idx];
        uint32_t before = lk->total;

        if (lk->st != LS_CONNECTED || (used[idx] && lk->reply_pending)) {
            continue;
        }
        link_pump(lk, tun_now(), TUN_LINK_BUDGET - used[idx]);
        if (lk->total != before) {
            s_next_link = (uint8_t)((idx + 1u) % CAM_TUNNEL_MAX_STREAMS);
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: link_open
*    功能说明: 服务器要求新开一路(或未知 sid 数据触发): 分配槽位并非阻塞连接目标
*    形    参: sid - 隧道流号(bit12~14 目标通道)
*    返 回 值: 无
*********************************************************************************************************
*/
static void link_open(uint16_t sid)
{
    cam_tunnel_link_t *lk = NULL;
    struct sockaddr_in sa;
    uint8_t i;
    int rc;

    if (link_find(sid) != NULL) {
        return;                         /* 重复 OPEN */
    }
    for (i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++) {
        if (s_links[i].sid == 0) {
            lk = &s_links[i];
            break;
        }
    }
    if (lk == NULL) {
        ESP_LOGW(TAG, "no free stream slot for sid=0x%04X", (unsigned)sid);
        (void)tun_frame(FRAME_CLOSE, sid, NULL, 0);
        return;
    }
    memset(lk, 0, sizeof(*lk));
    lk->fd = -1;
    lk->sid = sid;
    lk->st = LS_CLOSING;                /* 默认失败态: 参数非法/连接失败都走 CLOSING, 下一轮发 CLOSE */
    lk->tgt = (uint8_t)((sid >> 12) & 0x07U);
    if (lk->tgt > TUN_SID_TGT_MAX) {
        lk->tgt = 0;
    }
    lk->tick = tun_now();
    if (tun_target_get(lk->tgt, lk->tip, &lk->tport) == 0) {
        ESP_LOGW(TAG, "sid=0x%04X target %u not configured", (unsigned)sid, (unsigned)lk->tgt);
        return;
    }
    /* 转发目标以 PC 助手通道为准: 同步到内存镜像 mode 供 Web 只读显示(不写 NVS, 无 Flash 磨损) */
    {
        tunnel_param_t *tp = app_get_tunnel_param_function();
        if (tp->mode != lk->tgt) {
            tp->mode = lk->tgt;
            ESP_LOGI(TAG, "target follow PC assistant -> %u", (unsigned)lk->tgt);
        }
    }
    lk->fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (lk->fd < 0) {
        ESP_LOGW(TAG, "sid=0x%04X socket fail errno=%d", (unsigned)sid, errno);
        lk->fd = -1;
        return;
    }
    sock_set_nonblock(lk->fd);
    sock_set_nodelay(lk->fd);
    if (lk->tip[0] != 127) {
        /* 摄像机目标: 先看已有检测结果, 网络故障/有线口未就绪不发起连接 */
        if (cam_net_state((uint8_t)(lk->tgt - 1)) == CAM_TUNNEL_CAM_FAIL) {
            ESP_LOGW(TAG, "sid=0x%04X cam %u network fault, not forwarded", (unsigned)sid, (unsigned)lk->tgt);
            (void)close(lk->fd);
            lk->fd = -1;
            return;
        }
        if (link_bind_wired(lk->fd) == 0) {
            ESP_LOGW(TAG, "sid=0x%04X wired netif not ready", (unsigned)sid);
            (void)close(lk->fd);
            lk->fd = -1;
            return;
        }
    }
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(lk->tport);
    sa.sin_addr.s_addr = htonl(((uint32_t)lk->tip[0] << 24) | ((uint32_t)lk->tip[1] << 16) |
                               ((uint32_t)lk->tip[2] << 8) | (uint32_t)lk->tip[3]);
    rc = connect(lk->fd, (struct sockaddr *)&sa, sizeof(sa));
    lk->connect_tick = tun_now();
    if (rc == 0) {
        lk->st = LS_CONNECTED;
        lk->tick = lk->connect_tick;
    } else if (errno == EINPROGRESS) {
        lk->st = LS_CONNECTING;
    } else {
        ESP_LOGW(TAG, "sid=0x%04X target %u (%u.%u.%u.%u:%u) connect fail errno=%d",
                 (unsigned)sid, (unsigned)lk->tgt, lk->tip[0], lk->tip[1], lk->tip[2], lk->tip[3],
                 (unsigned)lk->tport, errno);
        (void)close(lk->fd);
        lk->fd = -1;
        return;
    }
    ESP_LOGI(TAG, "sid=0x%04X -> target %u (%u.%u.%u.%u:%u)", (unsigned)sid, (unsigned)lk->tgt,
             lk->tip[0], lk->tip[1], lk->tip[2], lk->tip[3], (unsigned)lk->tport);
}

/* ---------------- 隧道侧 ---------------- */

/*
*********************************************************************************************************
*    函 数 名: tunnel_handle_frame
*    功能说明: 处理一帧。返回 1 表示暂不能消费该帧(某路暂存区满), 需保留帧稍后重试
*    形    参: type/sid/len - 帧头  payload - payload 起始指针
*    返 回 值: 0 已处理  1 稍后重试
*********************************************************************************************************
*/
static int8_t tunnel_handle_frame(uint8_t type, uint16_t sid, const uint8_t *payload, uint16_t len)
{
    cam_tunnel_link_t *lk;

    switch (type) {
        case FRAME_OPEN:
            link_open(sid);
            break;

        case FRAME_DATA:
            lk = link_find(sid);
            if (lk == NULL) {
                link_open(sid);         /* 没收到 OPEN 就来了 DATA: 直接用这块数据建链 */
                lk = link_find(sid);
            }
            if ((lk != NULL) && (lk->st != LS_CLOSING)) {
                if (lk->wlen > lk->woff) {
                    return 1;           /* 上一帧还没写进目标, 等一会再处理这一帧 */
                }
                lk->tick = tun_now();
                /* 仅匹配板端正在等待的随机标记。测试尾部始终消费到 CLOSE。 */
                if (lk->st == LS_DIAG) {
                    tunnel_diag_receive(lk->diag_lane, lk->diag_run, len);
                    break;
                }
                if (lk->tgt == 0 && !lk->total && !lk->reply_pending) {
                    lk->diag_lane = tunnel_diag_match(payload, len, &lk->diag_run);
                    if (lk->diag_lane) {
                        close(lk->fd);
                        lk->fd = -1;
                        lk->st = LS_DIAG;
                        break;
                    }
                }
                /* keep-alive 上新 GET 可重新探测，避免上个大文件的旁路影响下一份 JS。 */
                if (len >= 4 && memcmp(payload, "GET ", 4) == 0) {
                    lk->lz_skip_shift = 0;
                    lk->lz_raw_left = 0;
                    lk->lz_in = 0;
                    lk->lz_out = 0;
                }
                lk->reply_pending = 1;
                link_to_camera(lk, payload, len);
            }
            break;

        case FRAME_CLOSE:
            lk = link_find(sid);
            if (lk != NULL) {
                link_release(lk);       /* 浏览器/助手已断开, 直接释放, 不必回 CLOSE */
            }
            break;

        case FRAME_PING:
            if (tun_frame(FRAME_PONG, sid, NULL, 0) != 0) {
                s_pong_pending = 1;     /* 发送缓冲满: 记下, 主循环里续发 */
                s_pong_sid = sid;
            }
            break;

        case FRAME_CAPS_ACK:
            /* 服务器对压缩的答复: "Z1" 才启用; "Z0"/其它保持明文 */
            if ((len >= 2) && (payload[0] == 'Z')) {
                if ((payload[1] == '1') && !s_lz_disable && (s_td != NULL) && (s_lz_on == 0)) {
                    td_init(s_td);
                    s_lz_on = 1;
                    ESP_LOGI(TAG, "tx compression enabled (server %s:%u)", s_param.host, (unsigned)s_param.port);
                } else if (payload[1] == '0') {
                    s_lz_on = 0;
                }
            }
            break;

        default:
            break;
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: tunnel_dispatch
*    功能说明: 从 s_rx 拆帧并分发。返回 1 表示暂不能继续(保留未处理的字节)
*    形    参: 无
*    返 回 值: 1 背压暂缓  0 正常  -1 帧头非法需断开重连
*********************************************************************************************************
*/
static int8_t tunnel_dispatch(void)
{
    s_rx_blocked = 0;
    while (s_rx_len >= TUN_HDR_LEN) {
        uint16_t plen = (uint16_t)(((uint16_t)s_rx[3] << 8) | s_rx[4]);
        uint16_t need;
        uint16_t rest;
        int8_t r;

        if (plen > TUN_PAYLOAD_MAX) {
            ESP_LOGW(TAG, "bad frame header type=%u len=%u", (unsigned)s_rx[0], (unsigned)plen);
            return -1;
        }
        need = (uint16_t)(TUN_HDR_LEN + plen);
        if (s_rx_len < need) {
            return 0;                   /* 还没收全 */
        }
        r = tunnel_handle_frame(s_rx[0], (uint16_t)(((uint16_t)s_rx[1] << 8) | s_rx[2]),
                                &s_rx[TUN_HDR_LEN], plen);
        if (r > 0) {
            s_rx_blocked = 1;
            s_frame_tick = tun_now();   /* 本机背压不是字节流失步, 刷新 RX 停滞看门狗 */
            return 1;
        }
        rest = (uint16_t)(s_rx_len - need);
        if (rest > 0) {
            memmove(s_rx, &s_rx[need], rest);
        }
        s_rx_len = rest;
        s_frame_tick = tun_now();
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: tunnel_pump_rx
*    功能说明: 非阻塞读隧道 socket 并拆帧处理, 直到无数据/收到背压/出错
*    形    参: now - 当前毫秒
*    返 回 值: 0 正常  -1 隧道已断
*********************************************************************************************************
*/
static int tunnel_pump_rx(uint32_t now)
{
    for (;;) {
        uint16_t freeb = (uint16_t)(sizeof(s_rx) - s_rx_len);
        uint16_t want;
        ssize_t r;
        int8_t d;

        if (freeb < 256) {
            return 0;                   /* 缓冲满, 等下一轮 dispatch 消费 */
        }
        want = (freeb > TUN_RX_SEG_MAX) ? (uint16_t)TUN_RX_SEG_MAX : freeb;
        r = recv(s_tfd, &s_rx[s_rx_len], want, 0);
        if (r > 0) {
            s_rx_len = (uint16_t)(s_rx_len + r);
            s_bytes += (uint32_t)r;
            s_rx_bytes += (uint32_t)r;
            s_last_rx = now;
            d = tunnel_dispatch();
            if (d < 0) {
                return -1;
            }
            if (d > 0) {
                return 0;               /* 某路背压: 暂停读隧道, 等 link_flush 腾出空间 */
            }
        } else if (r == 0) {
            ESP_LOGW(TAG, "server closed connection");
            return -1;
        } else if ((errno == EAGAIN) || (errno == EWOULDBLOCK) || (errno == EINTR)) {
            return 0;
        } else {
            ESP_LOGW(TAG, "tunnel recv errno=%d", errno);
            return -1;
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: tunnel_cleanup
*    功能说明: 断开隧道时的统一清理(释放所有流、关闭隧道 socket、清空收发缓冲与压缩状态)
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void tunnel_cleanup(void)
{
    uint8_t i;

    for (i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++) {
        if (s_links[i].sid != 0) {
            link_release(&s_links[i]);
        }
    }
    if (s_tfd >= 0) {
        (void)close(s_tfd);
        s_tfd = -1;
    }
    s_rx_len = 0;
    s_rx_blocked = 0;
    s_next_link = 0;
    s_txh = 0;
    s_txt = 0;
    s_tx_tick = tun_now();
    s_frame_tick = tun_now();
    s_lz_on = 0;                        /* 压缩状态随隧道连接走: 重连后重新协商、历史从头开始 */
    s_pong_pending = 0;
}

/*
*********************************************************************************************************
*    函 数 名: tunnel_retry_delay
*    功能说明: 连接失败后的等待时间(连续失败越多次等越久)
*    形    参: 无
*    返 回 值: 毫秒
*********************************************************************************************************
*/
static uint32_t tunnel_retry_delay(void)
{
    return (s_fail_count >= TUN_RETRY_SLOW_NUM) ? TUN_RETRY_SLOW_MS : TUN_RETRY_MS;
}

/*
*********************************************************************************************************
*    函 数 名: tunnel_connect_start
*    功能说明: 发起到隧道服务器的连接(绑定 4G RNDIS 网卡, 非阻塞 connect)
*    形    参: now - 当前毫秒
*    返 回 值: 无(失败时 s_tfd 仍为 -1 并已设置重试时间)
*********************************************************************************************************
*/
static void tunnel_connect_start(uint32_t now)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    char portstr[8];
    const char *ifname;
    int fd;
    int rc;

    s_fail_count++;
    s_retry_tick = (uint32_t)(now + tunnel_retry_delay());
    s_state = CAM_TUNNEL_ST_RETRY;

    /* 从 app 层取最新参数(网页/平台可能刚改过) */
    memcpy(&s_param, app_get_tunnel_param_function(), sizeof(s_param));
    s_param.host[sizeof(s_param.host) - 1] = '\0';
    s_param.token[sizeof(s_param.token) - 1] = '\0';
    if ((s_param.host[0] == '\0') || (s_param.port == 0) || (s_param.token[0] == '\0')) {
        ESP_LOGW(TAG, "param invalid (host/port/token empty)");
        return;
    }
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    (void)snprintf(portstr, sizeof(portstr), "%u", (unsigned)s_param.port);
    rc = getaddrinfo(s_param.host, portstr, &hints, &res);
    if ((rc != 0) || (res == NULL)) {
        ESP_LOGW(TAG, "resolve %s failed rc=%d", s_param.host, rc);
        return;
    }
    fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        ESP_LOGW(TAG, "tunnel socket fail errno=%d", errno);
        freeaddrinfo(res);
        return;
    }
    sock_set_nonblock(fd);
    sock_set_nodelay(fd);
    /* 隧道必须走 4G: 显式绑 RNDIS 网卡名(板载以太网同时在线时 lwIP 默认可能选到 eth) */
    ifname = ml353_rndis_get_ifname();
    if ((ifname != NULL) && (ifname[0] != '\0')) {
        if (sock_bind_iface(fd, ifname) != 0) {
            ESP_LOGW(TAG, "bind tunnel to RNDIS netif %s failed errno=%d", ifname, errno);
        }
    } else {
        ESP_LOGW(TAG, "get RNDIS netif name failed, use default route");
    }
    rc = connect(fd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);
    if ((rc != 0) && (errno != EINPROGRESS)) {
        ESP_LOGW(TAG, "connect %s:%u failed errno=%d", s_param.host, (unsigned)s_param.port, errno);
        (void)close(fd);
        return;
    }
    s_tfd = fd;
    s_connect_tick = now;
    s_state = CAM_TUNNEL_ST_CONNECTING;
    ESP_LOGI(TAG, "connecting %s:%u ...", s_param.host, (unsigned)s_param.port);
}

/*
*********************************************************************************************************
*    函 数 名: tunnel_connected
*    功能说明: 隧道 connect 完成检测; 连上后发 AUTH + CAPS 并切换为已连接状态
*    形    参: now - 当前毫秒
*    返 回 值: 1 连接失败已清理并安排重试  0 仍在连接或已连上
*********************************************************************************************************
*/
static uint8_t tunnel_connected(uint32_t now)
{
    int err = 0;
    uint32_t dev_id = 0;
    struct device_param *dev;
    uint8_t n = 0;
    uint8_t k;
    uint8_t tip[4];
    uint16_t tport;

    if (!sock_connect_done(s_tfd, &err)) {
        if ((uint32_t)(now - s_connect_tick) < TUN_CONNECT_MS) {
            return 0;
        }
        err = ETIMEDOUT;
    }
    if (err != 0) {
        ESP_LOGW(TAG, "connect server failed err=%d", err);
        tunnel_cleanup();
        s_retry_tick = (uint32_t)(now + tunnel_retry_delay());
        s_state = CAM_TUNNEL_ST_RETRY;
        return 1;
    }
    s_rx_len = 0;
    s_txh = 0;
    s_txt = 0;
    s_tx_tick = now;
    s_frame_tick = now;
    s_last_rx = now;
    s_auth_tick = now;
    s_log_tick = now;

    /* AUTH = "token|6位设备ID"(平台设备编号低 24 位) */
    dev = (struct device_param *)app_get_device_param_function();
    if (dev != NULL) {
        dev_id = (uint32_t)(dev->id.i & 0x00FFFFFFUL);
    }
    (void)snprintf(s_auth_payload, sizeof(s_auth_payload), "%s|%06lX",
                   s_param.token, (unsigned long)dev_id);
    (void)tun_frame(FRAME_AUTH, 0, (const uint8_t *)s_auth_payload, (uint16_t)strlen(s_auth_payload));
#if (TUN_TX_COMPRESS != 0)
    if ((s_td != NULL) && (s_lz_disable == 0)) {
        (void)tun_frame(FRAME_CAPS, 0, (const uint8_t *)"Z1", 2);
    }
#endif
    (void)tun_flush();
    s_fail_count = 0;
    s_auth_fail = 0;
    tun_rate_sample(tun_now(), true);
    s_state = CAM_TUNNEL_ST_CONNECTED;
    for (k = 0; k < CAM_TUNNEL_CAM_MAX; k++) {
        if (tun_target_get((uint8_t)(k + 1), tip, &tport) != 0) {
            n++;
        }
    }
    ESP_LOGI(TAG, "connected %s:%u dev=%06lX, forward local web + %u camera(s)",
             s_param.host, (unsigned)s_param.port, (unsigned long)dev_id, (unsigned)n);
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: tunnel_down
*    功能说明: 隧道断开: 统一清理并按退避间隔安排重连
*    形    参: now - 当前毫秒  err - 错误码(仅日志)
*    返 回 值: 无
*********************************************************************************************************
*/
static void tunnel_down(uint32_t now, int err)
{
    s_auth_fail = (uint8_t)((s_state == CAM_TUNNEL_ST_CONNECTED) &&
                            ((uint32_t)(now - s_auth_tick) < TUN_AUTH_FAIL_MS));
    ESP_LOGW(TAG, "down err=%d%s", err, (s_auth_fail != 0) ? " (auth rejected? check token)" : "");
    s_fail_count++;
    s_retry_tick = (uint32_t)(now + tunnel_retry_delay());
    tunnel_cleanup();
    s_state = CAM_TUNNEL_ST_RETRY;
}

/*
*********************************************************************************************************
*    函 数 名: tun_rate_avg
*    功能说明: 以实际经过的毫秒数计算 KiB/s，使用 64 位中间值避免溢出
*    形    参: bytes - 字节数  ms - 周期毫秒数
*    返 回 值: KiB/s
*********************************************************************************************************
*/
static uint32_t tun_rate_avg(uint32_t bytes, uint32_t ms)
{
    return ms ? (uint32_t)(((uint64_t)bytes * 1000u / ms) >> 10) : 0;
}

/*
*********************************************************************************************************
*    函 数 名: tun_rate_sample
*    功能说明: 采集应用原始字节、隧道 send 及网卡提交速率，耗时含任务被抢占的时间
*    形    参: now - 当前毫秒  reset - 重连时重置采样基线
*    返 回 值: 无
*********************************************************************************************************
*/
static void tun_rate_sample(uint32_t now, bool reset)
{
    static uint32_t last_app, last_us, last_busy;
    static uint32_t session, base_ack, last_ack;
    static bool have_ack;
    static ml353_rndis_tx_stat_t last_usb;
    uint32_t ms = now - s_rate_sec_tick;
    cam_tunnel_speed_t speed = {0};
    ml353_rndis_tx_stat_t usb;

    if (!reset && ms < 1000u) {
        return;
    }
    /* 所有计数来自同一周期，串口读取时不持有 socket。ACK 序号只输出会话相对值。 */
    tunnel_diag_tcp(s_tfd, &speed.tcp);
    usb = ml353_rndis_get_tx_stat();
    if (reset) {
        session++;
        have_ack = false;
    }
    if (speed.tcp.valid) {
        uint32_t ack = speed.tcp.ack_seq;
        if (have_ack) {
            speed.ack_kib = tun_rate_avg(ack - last_ack, ms);
        } else {
            base_ack = ack;
        }
        speed.tcp.ack_seq -= base_ack;
        last_ack = ack;
        have_ack = true;
    } else {
        have_ack = false;
    }
    speed.tick_ms = now;
    speed.session = session;
    speed.app_bytes = s_app_bytes;
    speed.lz_in = s_lz_in;
    speed.lz_out = s_lz_out;
    speed.comp_us = s_compress_us;
    speed.tx_bytes = s_tx_bytes;
    speed.usb_bytes = usb.bytes;
    speed.usb_us = usb.submit_us;
    speed.usb_err = usb.errors;
    speed.busy_total = s_send_busy;
    if (!reset) {
        speed.app_kib = tun_rate_avg(s_app_bytes - last_app, ms);
        speed.tx_kib = tun_rate_avg(s_tx_bytes - s_rate_sec_tx, ms);
        speed.rndis_kib = tun_rate_avg(usb.bytes - last_usb.bytes, ms);
        speed.compression_ms = (s_compress_us - last_us) / 1000u;
        speed.submit_ms = (usb.submit_us - last_usb.submit_us) / 1000u;
        speed.send_busy = s_send_busy - last_busy;
        speed.rndis_errors = usb.errors - last_usb.errors;
        speed.queued = txq_count();
        speed.lz_on = s_lz_on;
        if (speed.tx_kib > s_rate_peak_kb) {
            s_rate_peak_kb = speed.tx_kib;
        }
    }
    last_app = s_app_bytes;
    last_us = s_compress_us;
    last_busy = s_send_busy;
    last_usb = usb;
    s_rate_sec_tx = s_tx_bytes;
    s_rate_sec_tick = now;
    portENTER_CRITICAL(&s_rate_lock);
    s_speed = speed;
    portEXIT_CRITICAL(&s_rate_lock);
    if (speed.rndis_errors) {
        ESP_LOGW(TAG, "RNDIS tx errors=%u, internal free=%u", (unsigned)speed.rndis_errors,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (speed.app_kib || speed.tx_kib) {
        ESP_LOGD(TAG, "KiB/s app=%u tx=%u rndis=%u lz=%u comp_ms=%u usb_ms=%u busy=%u err=%u q=%u",
                 (unsigned)speed.app_kib, (unsigned)speed.tx_kib, (unsigned)speed.rndis_kib,
                 (unsigned)speed.lz_on, (unsigned)speed.compression_ms, (unsigned)speed.submit_ms,
                 (unsigned)speed.send_busy, (unsigned)speed.rndis_errors, (unsigned)speed.queued);
    }
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_get_speed
*    功能说明: 供命令行跨任务读取最近一次采样
*    形    参: 无
*    返 回 值: 最近一个采样周期的统计
*********************************************************************************************************
*/
cam_tunnel_speed_t cam_tunnel_get_speed(void)
{
    cam_tunnel_speed_t speed = {0};

    portENTER_CRITICAL(&s_rate_lock);
    if (s_state == CAM_TUNNEL_ST_CONNECTED) {
        speed = s_speed;
    }
    portEXIT_CRITICAL(&s_rate_lock);
    return speed;
}

/*
*********************************************************************************************************
*    函 数 名: tun_alive_report
*    功能说明: 周期诊断日志(每 TUN_LOG_MS 一次): 并发路数、收发字节与速率、压缩统计、当前堆余量
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void tun_alive_report(void)
{
    static uint32_t s_last_ms = 0;
    static uint32_t s_last_rx = 0;
    static uint32_t s_last_tx = 0;
    uint32_t now = tun_now();
    uint32_t ms = (uint32_t)(now - s_last_ms);
    uint32_t rx;
    uint32_t tx;
    uint32_t bytes = 0;
    uint8_t streams = 0;
    uint8_t raw = 0;
    uint8_t i;

    if (ms == 0) {
        ms = 1;
    }
    rx = s_rx_bytes - s_last_rx;
    tx = s_tx_bytes - s_last_tx;
    s_last_ms = now;
    s_last_rx = s_rx_bytes;
    s_last_tx = s_tx_bytes;
    cam_tunnel_get_stat(NULL, &bytes, &streams);
    for (i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++) {
        if ((s_links[i].sid != 0) && (s_links[i].lz_raw_left != 0)) {
            raw++;
        }
    }
    ESP_LOGI(TAG, "alive streams=%u bytes=%lu | rx=%luKB(%luKB/s) tx=%luKB(%luKB/s) peak=%luKB/s"
             " | lz=%u in=%lu out=%lu raw=%u | heap=%lu",
             (unsigned)streams, (unsigned long)bytes,
             (unsigned long)(rx >> 10), (unsigned long)tun_rate_avg(rx, ms),
             (unsigned long)(tx >> 10), (unsigned long)tun_rate_avg(tx, ms),
             (unsigned long)s_rate_peak_kb,
             (unsigned)s_lz_on, (unsigned long)s_lz_in, (unsigned long)s_lz_out, (unsigned)raw,
             (unsigned long)esp_get_free_heap_size());
    s_rate_peak_kb = 0;
}

/*
*********************************************************************************************************
*    函 数 名: tunnel_wait
*    功能说明: 用 select 等待任一 socket 事件(隧道可读/可写、各流可读/可写), 最长 TUN_POLL_MS
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void tunnel_wait(void)
{
    fd_set rfds;
    fd_set wfds;
    fd_set efds;
    struct timeval tv;
    int maxfd = s_tfd;
    int i;
    uint8_t immediate = 0;

    FD_ZERO(&rfds);
    FD_ZERO(&wfds);
    FD_ZERO(&efds);
    if (s_tfd >= 0) {
        if ((s_rx_blocked == 0) && ((uint32_t)(sizeof(s_rx) - s_rx_len) >= 256u)) {
            FD_SET(s_tfd, &rfds);
        }
        if (txq_count() != 0) {
            FD_SET(s_tfd, &wfds);
        }
    }
    if (s_rx_blocked != 0) {
        /* 队首帧因某路待写数据被挡住: 若该路暂存已清空, 下一轮 dispatch 可立即推进, 不再等 */
        uint8_t any_w = 0;
        for (i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++) {
            if ((s_links[i].sid != 0) && (s_links[i].wlen > s_links[i].woff)) {
                any_w = 1;
                break;
            }
        }
        if (any_w == 0) {
            immediate = 1;
        }
    }
    for (i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++) {
        cam_tunnel_link_t *lk = &s_links[i];
        uint16_t need;

        if ((lk->sid == 0) || (lk->st == LS_CLOSING) || (lk->fd < 0)) {
            continue;
        }
        if (lk->fd > maxfd) {
            maxfd = lk->fd;
        }
        if (lk->st == LS_CONNECTING) {
            FD_SET(lk->fd, &wfds);
            FD_SET(lk->fd, &efds);
            continue;
        }
        if (lk->wlen > lk->woff) {
            FD_SET(lk->fd, &wfds);
        }
        need = ((s_lz_on != 0) && (lk->lz_raw_left == 0)) ? (uint16_t)TUN_LZ_PRE_MAX
                                                         : (uint16_t)(TUN_HDR_LEN + TUN_CHUNK);
        if (lk->poff < lk->plen) {
            /* 还有待转发数据且发送缓冲放得下: 立即回主循环推进, 不等 select 超时(每帧少等 5ms) */
            if (txq_free() >= need + TUN_CTRL_RESERVE) {
                immediate = 1;
            }
        } else if (txq_free() >= need + TUN_CTRL_RESERVE) {
            FD_SET(lk->fd, &rfds);
        }
    }
    if (immediate != 0) {
        return;
    }
    if (maxfd < 0) {
        vTaskDelay(pdMS_TO_TICKS(TUN_POLL_MS));
        return;
    }
    tv.tv_sec = 0;
    tv.tv_usec = (long)TUN_POLL_MS * 1000L;
    (void)select(maxfd + 1, &rfds, &wfds, &efds, &tv);
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_task
*    功能说明: 隧道任务主循环
*    形    参: pvParameters - 未用到
*    返 回 值: 无
*********************************************************************************************************
*/
void cam_tunnel_task(void *pvParameters)
{
    tunnel_param_t *param;
    uint8_t i;
    int8_t d;

    (void)pvParameters;
    s_tfd = -1;
    for (i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++) {
        memset(&s_links[i], 0, sizeof(s_links[i]));
        s_links[i].fd = -1;
    }
    memset(&s_param, 0, sizeof(s_param));
    s_state = CAM_TUNNEL_ST_OFF;

    /* 压缩状态随机访问频繁，优先放片内，内存不足时回落 PSRAM。 */
    ESP_LOGI(TAG, "task started, internal free=%lu largest=%lu",
             (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= sizeof(td_t) + TUN_INTERNAL_RESERVE &&
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= sizeof(td_t)) {
        s_td = (td_t *)heap_caps_calloc(1, sizeof(td_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (s_td != NULL) {
        ESP_LOGI(TAG, "td in INTERNAL ram (%u bytes)", (unsigned)sizeof(td_t));
    } else {
        s_td = (td_t *)heap_caps_calloc(1, sizeof(td_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_td != NULL) {
            ESP_LOGI(TAG, "td in PSRAM (%u bytes)", (unsigned)sizeof(td_t));
        }
    }
    ESP_LOGI(TAG, "task started, tx_compress=%s, free heap=%lu",
             !s_td ? "off(no mem)" : (s_lz_disable ? "disabled" : "negotiate"),
             (unsigned long)esp_get_free_heap_size());

    vTaskDelay(pdMS_TO_TICKS(3000));    /* 等 4G 模组上电/RNDIS 初始化 */

    for (;;) {
        uint32_t now;

        wdt_feed();

        if (s_reload != 0) {
            s_reload = 0;
            if (s_tfd >= 0) {
                ESP_LOGI(TAG, "param changed, reconnect");
                tunnel_cleanup();
            }
            s_retry_tick = 0;
            s_fail_count = 0;
        }
        param = app_get_tunnel_param_function();
        if (param->enable == 0) {
            if (s_tfd >= 0) {
                ESP_LOGI(TAG, "disabled");
                tunnel_cleanup();
            }
            s_state = CAM_TUNNEL_ST_OFF;
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        now = tun_now();

        if (s_tfd < 0) {
            /* 未连接: 等待 RNDIS 网卡就绪与重试间隔 */
            if (!ml353_rndis_is_up()) {
                s_state = CAM_TUNNEL_ST_WAIT_NET;
            } else if ((int32_t)(now - s_retry_tick) >= 0) {
                tunnel_connect_start(now);
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (s_state == CAM_TUNNEL_ST_CONNECTING) {
            if (tunnel_connected(now) != 0) {
                vTaskDelay(pdMS_TO_TICKS(TUN_POLL_MS));
                continue;
            }
            if (s_state == CAM_TUNNEL_ST_CONNECTING) {
                vTaskDelay(pdMS_TO_TICKS(TUN_POLL_MS));
                continue;
            }
        }

        /* ---- 已连接: 收发 + 各路转发 ---- */
        d = tunnel_dispatch();
        if (d < 0) {
            tunnel_down(tun_now(), -1);
            continue;
        }
        if (d == 0) {
            if (tunnel_pump_rx(now) != 0) {
                tunnel_down(tun_now(), -1);
                continue;
            }
        }
        now = tun_now();
        for (i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++) {
            if (s_links[i].sid != 0) {
                link_poll(&s_links[i], now);
            }
        }
        if ((s_pong_pending != 0) && (txq_free() >= TUN_HDR_LEN)) {
            if (tun_frame(FRAME_PONG, s_pong_sid, NULL, 0) == 0) {
                s_pong_pending = 0;
            }
        }
        link_schedule();
        if (tun_flush() != 0) {
            tunnel_down(tun_now(), -1);
            continue;
        }
        now = tun_now();
        if ((s_txt != s_txh) && ((uint32_t)(now - s_tx_tick) >= TUN_TX_STALL_MS)) {
            ESP_LOGW(TAG, "tx stuck %us (txq=%u), reconnect",
                     (unsigned)(TUN_TX_STALL_MS / 1000), (unsigned)txq_count());
            tunnel_down(now, ETIMEDOUT);
            continue;
        }
        if ((s_rx_len != 0) && ((uint32_t)(now - s_frame_tick) >= TUN_RX_STALL_MS)) {
            ESP_LOGW(TAG, "rx stuck %us (rx=%u hdr=%02X%02X%02X%02X%02X), reconnect",
                     (unsigned)(TUN_RX_STALL_MS / 1000), (unsigned)s_rx_len,
                     (unsigned)s_rx[0], (unsigned)s_rx[1], (unsigned)s_rx[2],
                     (unsigned)s_rx[3], (unsigned)s_rx[4]);
            tunnel_down(now, ETIMEDOUT);
            continue;
        }
        if ((uint32_t)(now - s_last_rx) >= TUN_HALF_OPEN_MS) {
            ESP_LOGW(TAG, "no data %us, half-open, reconnect", (unsigned)(TUN_HALF_OPEN_MS / 1000));
            tunnel_cleanup();
            s_retry_tick = 0;
            s_fail_count = 0;
            s_auth_fail = 0;
            s_state = CAM_TUNNEL_ST_RETRY;
            continue;
        }
        tun_rate_sample(now, false);
        if ((uint32_t)(now - s_log_tick) >= TUN_LOG_MS) {
            s_log_tick = now;
            tun_alive_report();
        }
        tunnel_wait();
    }
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_set_lz
*    功能说明: 诊断开关: 允许/禁止发送方向 CAPS 压缩(禁止后重连为明文 DATA), 便于对比真实上行带宽
*    形    参: enable - 1 允许压缩(默认)  0 禁止压缩
*    返 回 值: 无
*********************************************************************************************************
*/
void cam_tunnel_set_lz(uint8_t enable)
{
    s_lz_disable = (enable == 0) ? 1 : 0;
    cam_tunnel_reload();
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_get_lz
*    功能说明: 查询诊断开关状态
*    形    参: 无
*    返 回 值: 1 允许压缩  0 已禁止压缩
*********************************************************************************************************
*/
uint8_t cam_tunnel_get_lz(void)
{
    return (s_lz_disable == 0) ? 1 : 0;
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_reload
*    功能说明: 参数被修改后置位, 通知隧道任务断开并按新参数重连
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void cam_tunnel_reload(void)
{
    s_reload = 1;
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_get_state
*    功能说明: 读取当前运行状态(网页显示用)
*    形    参: 无
*    返 回 值: cam_tunnel_state_e
*********************************************************************************************************
*/
cam_tunnel_state_e cam_tunnel_get_state(void)
{
    if (s_state == CAM_TUNNEL_ST_RETRY) {
        return (s_auth_fail != 0) ? CAM_TUNNEL_ST_AUTH_FAIL : CAM_TUNNEL_ST_RETRY;
    }
    return s_state;
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_get_stat
*    功能说明: 读取运行统计(网页显示用)
*    形    参: blocked - 累计拦截次数(恒 0)  bytes - 累计转发字节  streams - 当前并发路数(可为 NULL)
*    返 回 值: 无
*********************************************************************************************************
*/
void cam_tunnel_get_stat(uint32_t *blocked, uint32_t *bytes, uint8_t *streams)
{
    uint8_t i;
    uint8_t n = 0;

    if (blocked != NULL) {
        *blocked = s_blocked;
    }
    if (bytes != NULL) {
        *bytes = s_bytes;
    }
    for (i = 0; i < CAM_TUNNEL_MAX_STREAMS; i++) {
        if (s_links[i].sid != 0) {
            n++;
        }
    }
    if (streams != NULL) {
        *streams = n;
    }
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_get_cam_state
*    功能说明: 查询摄像机连通状态(取 det 模块已有网络检测结果)
*    形    参: idx 摄像机序号 0~5
*    返 回 值: CAM_TUNNEL_CAM_UNKNOWN / CAM_TUNNEL_CAM_OK / CAM_TUNNEL_CAM_FAIL
*********************************************************************************************************
*/
uint8_t cam_tunnel_get_cam_state(uint8_t idx)
{
    return cam_net_state(idx);
}

/******************************************  (END OF FILE) **********************************************/
