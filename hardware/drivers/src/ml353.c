/*
*********************************************************************************************************
*    模块名称: ML353 4G 模组 AT 与 USB RNDIS Socket 驱动（esp_modem AT + iot_usbh_rndis 数据面）
*    功能说明: UART4，115200 8N1，常驻 AT 命令模式（DTE/DCE 由 esp_modem_new 创建，AT 文本指令经
*              esp_modem_command 串行收发；URC 回调处理 +MATREADY）。TCP 业务走 USB RNDIS 网卡：
*              ESP32-P4 USB-OTG1 全速口（内部 FS PHY，DM=GPIO26/DP=GPIO27，原理图 USBFS_N/USBFS_P）
*              接官方 iot_usbh_rndis + iot_eth + esp_netif（DHCP Client，见 ml353_rndis.c），模组侧
*              通过 AT+MDIALUPCFG="mode",0（不支持时回退 AT+QCFG="usbnet",3）切到 RNDIS 并硬重启生效，
*              随后 AT+MDIALUP=1,1 发起 USB 网卡拨号；业务经标准 lwIP socket + SO_BINDTODEVICE 绑定
*              RNDIS 网卡收发，link 编号语义与旧 ml353_mip_* 保持一致（不再使用 ATD*99# PPP）。
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.1    2026-12-21   --       改用 UART4，避免与控制板重复安装 UART2 导致启动失败
*        V1.2    2026-12-25   --       创建 esp_modem 前初始化 lwIP 与默认事件循环，修复 netif 注册事件中止
*        V1.3    2026-12-25   --       开启详细错误码，自检打印 CPIN 应答原文；SIM 就绪查询可带回应答内容
*        V1.4    2026-12-25   --       启动/复位后自动选择 SIM 卡槽（默认贴片卡 SIM2/USIM1）并设 CFUN=1 等待读卡就绪
*        V1.5    2026-12-26   --       移除 esp_modem 传输层（不支持无换行 > 提示符与含 0x00 裸数据、URC 未编译），
*                                      改为 UART4 原生驱动 + RX 解析任务，新增 ml353_mip_* Socket 与 PDP 接口
*        V1.6    2026-12-26   --       rtcp_id 改为 uint16_t 并补类型转换，消除 GCC 15.2 -Werror=type-limits 报错
*        V2.0    2026-12-28   --       改用 espressif/esp_modem 官方组件：DTE/DCE 生命周期、AT 命令引擎与 URC
*                                      回调由 esp_modem 管理，新增 AT 流程追踪与模组信息快照，接口保持兼容
*        V2.1    2026-12-28   --       修复 esp_modem_new 抛异常 abort 重启：esp_modem 2.1 的 DCE_T 无条件构造 Netif
*                                      并注册 IP_EVENT 到默认事件循环，若默认事件循环未创建（main.c 中 ml353_init
*                                      先于 ethernet_init）则 ESP_MODEM_THROW 未捕获异常导致 abort；此处先确保
*                                      esp_netif_init/esp_event_loop_create_default 完成并传入非空 netif 占位
*        V2.2    2026-12-28   --       修复占位 netif 报 if_key duplicate：改用独立 if_key="ML353_AT" 的 inherent
*                                      配置拷贝（原 ESP_NETIF_DEFAULT_ETH 与有线网口同 key）；GPIO/信号量/流缓冲
*                                      加 s_hw_prepared 一次性保护，避免失败后每 3s 重试重复 gpio_config 报 GPIO[7/8/9]
*                                      conflict 并反复拨动模组电源控制脚
*        V2.3    2026-12-28   --       双卡自动选择：启动/复位后先短窗口探测 SIM1（外置插卡/USIM0），+CPIN: READY
*                                      且 ICCID 可读则使用 SIM1，否则回退 SIM2（贴片卡/USIM1）；新增
*                                      ml353_auto_select_sim/ml353_get_sim_slot，AT 失败时也回填应答原文便于排障
*        V2.4    2026-12-28   --       修复 SIM 反复切换与 ICCID 读取失败：读卡号指令改为模组实际支持的
*                                      AT+ICCID（原 AT+CICCID 无效），at_first_token 跳过 "+CGMM:/+ICCID:" 等
*                                      AT 应答前缀；记忆已确认卡槽，模组在线时复用，仅 PWRKEY/RESET/+MATREADY
*                                      后重探 SIM1，避免每个失败重试周期都拨动卡槽
*        V2.5    2026-12-28   --       按模块 CPIN 语义收敛选卡：存在性只用 AT+CPIN? 判定（不再要求 ICCID），
*                                      SIM1 不存在只切一次 SIM2 并驻留；SIM2 也未插卡/未就绪时原地只轮询
*                                      CPIN，不再切回 SIM1、不再反复 CFUN=0/5、不发冗余 SELECTSIMSLOT
*        V2.6    2026-12-28   --       ICCID 指令按 OneMO ML307/ML353 官方 SDK（cm_sim.c）修正为 AT*ICCID?
*                                      （非标准 AT+ICCID），at_first_token 同时跳过 "+"/"*" 应答前缀
*        V2.7    2026-12-28   --       修复 532 行注释内误写斜杠星号触发 -Werror=comment 编译失败导致无法链接新 bin
*        V2.8    2026-12-28   --       修复 PDP 激活卡死：OneMO ML353 无 MIPCALL 指令，ml353_pdp_activate 改用
*                                      标准 AT+CGACT? 查状态、AT+CGDCONT 配 APN、AT+CGACT=1,1 激活，
*                                      CGPADDR 兼容带/不带引号并最多重试 3 次读 IP
*        V2.9    2026-12-28   --       修复 CSQ 查询必失败：ml353_get_signal 原要求 rssi/ber 均非空，而业务
*                                      只取 rssi 传 ber=NULL 直接返回 ESP_ERR_INVALID_ARG；改为任一非空即可
*                                      （与 esp_modem_get_signal_quality 一致），失败时补读应答原文入日志
*        V2.10   2026-12-28   --       修复 MIPOPEN 超时：at_collect_line_cb 未记住已收到的 OK，对「先 OK
*                                      后异步 +MIPOPEN: <link>,0」的命令永远判不完成；MIPOPEN 改为手册 4 参数
*                                      （去掉硬编码 timeout=100/access_mode=0），失败日志同时打印指令与应答原文
*        V2.11   2026-12-28   --       修复 MIPOPEN 被模组拒绝（实板 rsp="unknown error"）：应答解析识别无
*                                      +CME ERROR 前缀的 "unknown error" 行并立即判失败（不再空等 20s 超时）；
*                                      MIPOPEN 改回参考工程 GPRS.c 的 6 参数写法（timeout=100,access_mode=0），
*                                      若被立即拒绝再退回 4 参数重试；失败时追加 AT+MIPOPEN=? / AT+MIPSTATE 诊断；
*                                      应答收集缓冲由栈上 768B 改为静态 4096B，shell `at AT+CLAC` 可打印完整指令表
*        V2.12   2026-12-29   --       改走 PPP 方案（实板确认 ML353A AT 固件无 MIP 指令集、支持 PPP）：移除
*                                      MIP* AT socket 与 +MIPURC 字节流解析，改为 esp_modem DATA 模式 + lwIP
*                                      PPPoS；新增 ml353_rndis_connect/stop/is_data_mode/is_up/get_ip，
*                                      ml353_tcp_open/send/read/close 改用 lwIP socket；PPP 数据态下 at_exec_locked
*                                      拒绝 AT；+MATREADY/模组复位标记 PPP 离线，等待上层整轮重初始化
*        V2.13   2026-12-29   --       PPP 数据态下 ml353_get_registration 返回缓存 CEREG（数据态 UART 不可发
*                                      AT，供 OTA/日志上传/网络状态检查复用）；ml353_tcp_open 解析与 connect 期间
*                                      不再持有 s_lock，避免连接等待阻塞其他链路 socket 收发；PPP 掉线退出时
*                                      同步清空 s_info.ip；补回 V2.12 改写误删的 at_wait_ctx_t/at_trace/ml353_now_ms
*        V2.14   2026-12-29   --       修复 AT 命令全超时（esp_modem_sync 通但 at_exec_locked 全 2s 超时）：
*                                      s_at_ctx 声明为 volatile 指针防止编译器跨调用缓存；每条命令发送前
*                                      重置 URC 行解析状态 urc_parser_reset()；OK/ERROR 行判定兼容首尾空白；
*                                      at_exec_locked 超时时打印应答原文与已收字节数便于定位
*        V2.15   2026-12-29   --       修复 PPP 在线后平台 TCP connect 20s 超时：板载以太网同时在线时 lwIP
*                                      会按默认网卡选路，4G socket 的 SYN 被发往 eth 而非 PPP 网口；ml353_tcp_open
*                                      创建 socket 后用 SO_BINDTODEVICE 绑定 PPP 网卡（esp_netif_get_netif_impl_name
*                                      取网卡名，如 "pp0"），并打印绑定结果
*        V2.16   2026-12-29   --       修复复位后模组偶发完全无 AT 应答（rsp_used=0）：ESP32 复位不会切断模组供电，
*                                      模组可能停留于上一会话（PPP 数据态/异常 AT 态），而 PWRKEY 脉冲在模组已上电
*                                      时只会把电源翻转关闭；冷启动与 AT 失败重试时改为先拉低 4G_CTRL 断电 1s
*                                      再上电，随后 PWRKEY 脉冲，确保模组每次从干净的上电状态启动
*        V2.17   2026-12-29   --       修复冷启动卡在选卡（实板 AT 轨迹：AT+CFUN? 回 +CFUN: 5 后 AT+CFUN=1 在 2s
*                                      内无任何回包）：ML353A 冷启动默认 CFUN=5，CFUN=1 需等射频/协议栈初始化
*                                      才回 OK，耗时可能 >2s；新增 sim_ensure_cfun1_locked()，CFUN=1 使用
*                                      ML353_CFUN_TIMEOUT_MS(8s)，且 CFUN=1 失败不再作为选卡失败；CPIN 轮询与
*                                      驻留槽分支会自动补发 CFUN=1，避免模组停在 CFUN=5 永不驻网
*        V2.18   2026-12-29   --       新增 ml353_rndis_get_ifname() 导出 PPP 网卡名，供 esp_http_client
*                                      绑定 4G 输出网卡（替代上层手写 SO_BINDTODEVICE）
*        V2.19   2026-12-30   --       数据面由 UART PPP 改为 USB RNDIS 网卡（USB FS GPIO26/27）：
*                                      UART4 不再切入 DATA 模式、常驻 AT 命令态，CSQ/CEREG 在线可查；
*                                      ml353_start 自动检查/切换模组 RNDIS 模式（需重启时自动断电重启并回读）；
*                                      ml353_ppp_* 保留函数签名作为兼容封装映射到 RNDIS 网卡
*        V2.20   2026-12-30   --       实板修正 ML353A RNDIS 拨号指令：模组要求三参数 AT+MDIALUP=1,1,0
*                                      （第 3 参 conn_interface=0 USB，两参数 MDIALUP=1,1 回 unknown error），
*                                      依次回退两参数 MDIALUP / MIPCALL / CGACT；拨号后主动重启 RNDIS 网卡
*                                      DHCP 客户端立即发起 Discover，避免等待 lwIP 长退避
*        V2.21   2026-12-30   --       实板调通：ml353_rndis_ensure_mode_locked 除 mode=0(RNDIS) 外强制确保
*                                      workmode=1（网卡模式，模组桥接蜂窝 PDP IP 到 RNDIS DHCP；原 workmode=0
*                                      路由模式下模组 DHCP 不应答）；拨号前先查 MDIALUP? 已连接则跳过重复拨号
*        V2.22   2026-12-31   --       移除 PPP 兼容封装与 MIP 旧命名：删除 ml353_ppp_stop/is_data_mode/is_up/get_ip/get_ifname，
*                                      ml353_ppp_start 更名 ml353_rndis_connect；ml353_mip_* 更名 ml353_tcp_*，
*                                      ML353_MIP_* 更名 ML353_TCP_LINK_*；关闭全部链路接口改名为 ml353_tcp_close_all
*        V2.23   2027-01-01   --       新增首选卡槽 s_sim_pref 与 ml353_set_sim_pref/ml353_get_sim_pref：Web 手动
*                                      选择卡槽后，冷启动/复位/模组自重启选卡时直接按该槽切卡并驻留（不探测回退）
*********************************************************************************************************
*/
#include "ml353.h"
#include "ml353_rndis.h"
#include "esp_modem_api.h"
#include "esp_modem_config.h"
#include "esp_modem_c_api_types.h"
#include "esp_netif.h"
#include "esp_netif_ppp.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "lwip/netif.h"
#include "lwip/netdb.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <limits.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"

#ifndef CONFIG_ESP_MODEM_URC_HANDLER
#error "ML353 PPP/AT driver requires CONFIG_ESP_MODEM_URC_HANDLER=y (see sdkconfig.defaults)"
#endif

#define ML353_RNDIS_WAIT_MS         15000      /* RNDIS USB 拨号并等待 DHCP IP 超时（默认） */
#define ML353_SOCK_SEND_TIMEOUT_MS  3000       /* send 遇 EAGAIN 时的等待上限 */
#define ML353_AT_LINE_MAX           512
#define ML353_AT_RSP_MAX            4096       /* 应答收集缓冲（静态 BSS，不放栈）：需容纳 AT+CLAC 支持指令表 */
#define ML353_UART_TX_MAX           384
#define ML353_DTE_BUFFER_SIZE       8192
#define ML353_CMD_TIMEOUT_WAIT      12000
#define ML353_SIM_PROBE_ATTEMPTS    3          /* SIM1 存在性 CPIN 短窗口探测次数，避免无卡时久等 */
#define ML353_SIM_PROBE_DELAY_MS    800        /* 每次探测间隔，总耗时约 2.4s */
#define ML353_SIM_WAIT_READY_MS     8000       /* 驻留卡槽后仅查 CPIN 的短窗口，超时交由 gsm 第 4 步继续等 */
#define ML353_SIM_WAIT_POLL_MS      1000       /* 驻留期间 AT+CPIN? 轮询间隔 */
#define ML353_CFUN_TIMEOUT_MS       8000       /* AT+CFUN=1 超时：模组射频/协议栈初始化可能超过 2s */

static const char *TAG = "ml353";
static esp_modem_dce_t *s_dce = NULL;
/* esp_modem 2.1 的 DCE 构造函数要求传入非空 netif（仅构造 Netif 包装，本驱动永不调用 set_mode(DATA)，
 * 该 netif 不承载流量；实际 4G 数据面为 ml353_rndis 的 USB RNDIS esp_netif） */
static esp_netif_t *s_modem_netif = NULL;
static SemaphoreHandle_t s_lock;
static ml353_at_trace_cb_t s_trace_cb = NULL;
static bool s_inited;
static bool s_pdp_ready;
static volatile uint32_t s_generation = 1;
static volatile uint32_t s_reset_count = 0;
static volatile uint32_t s_urc_count = 0;
static volatile uint32_t s_at_seq = 0;

/* AT 命令等待上下文：esp_modem_command 同步回调逐行喂入字节流，由 at_collect_line_cb 拼行并收集应答 */
typedef struct
{
    char *rsp;                      /* 应答收集缓冲（指向静态 s_at_rsp_buf，不占栈） */
    size_t rsp_cap;                 /* rsp 容量 */
    size_t rsp_used;                /* 已收集应答字节数 */
    bool overflow;                  /* 应答超出缓冲容量 */
    bool got_ok;                    /* 已收到 OK 行 */
    bool got_pass;                  /* 已收到 pass 关键字行 */
    bool require_ok;                /* 是否必须等到 OK 才算命令完成 */
    const char *pass;               /* 需匹配的关键字行（NULL 表示不要求） */
    const char *fail_prefix;        /* 失败前缀行（如 +MIPOPEN: 非 0 结果），命中即判失败 */
    const uint8_t *last_buf;        /* 上次回调的缓冲地址，用于检测缓冲区复用 */
    size_t parsed_len;              /* 已解析字节数 */
    char line[ML353_AT_LINE_MAX];   /* 当前行拼装缓冲 */
    size_t line_n;                  /* 当前行长度 */
    ml353_trace_result_t result;    /* 追踪结果（OK/FAIL/TIMEOUT） */
} at_wait_ctx_t;

static at_wait_ctx_t *volatile s_at_ctx = NULL; /* 当前 AT 命令上下文（esp_modem_command 异步回调访问，必须 volatile） */
static char s_at_rsp_buf[ML353_AT_RSP_MAX]; /* AT 应答收集静态缓冲（静态 BSS，需容纳 AT+CLAC 长应答） */

static ml353_info_t s_info = {
    .csq = 99,
    .ber = 99,
    .cereg = 0,
    .mipcall = 0,
    .sim_slot = ML353_SIM_SLOT_SIM1,
    .pdp_ready = false,
    .generation = 1,
};

typedef struct
{
    volatile bool open;
    volatile bool disconn;
    int fd;                         /* lwIP socket 句柄，未打开为 -1 */
} ml353_link_state_t;

static ml353_link_state_t s_links[ML353_TCP_LINK_MAX];
/* 已自动确认的卡槽（-1 表示尚未选卡或模组已重启需重探）；受 s_lock 保护，URC 内清零 */
static int s_confirmed_sim_slot = -1;
/* 首选卡槽（-1=自动：SIM1 优先回退 SIM2，0=SIM1 插卡，1=SIM2 贴片卡）；Web 手动切换后由 gsm 下发 */
static int s_sim_pref = -1;

/* URC 行缓冲（仅由 esp_modem UART RX 任务中的 URC 回调访问，无并发锁） */
static const uint8_t *s_urc_last_buf = NULL;
static size_t s_urc_parsed_len = 0;
static uint8_t s_urc_line[256];
static size_t s_urc_line_n = 0;

static void urc_parser_reset(void)
{
    s_urc_last_buf = NULL;
    s_urc_parsed_len = 0;
    s_urc_line_n = 0;
}

/* 关闭 link 对应 socket 并清除打开/断链标记（调用方已持有 s_lock 或处于单线程初始化路径） */
static void link_close_locked(int link)
{
    if (link < 0 || link >= ML353_TCP_LINK_MAX) {
        return;
    }
    if (s_links[link].fd >= 0) {
        (void)close(s_links[link].fd);
        s_links[link].fd = -1;
    }
    s_links[link].open = false;
    s_links[link].disconn = false;
}

/* 断链：关闭 socket 并保留“已断开”标记供 ml353_tcp_is_disconnected 感知 */
static void link_break_locked(int link)
{
    if (link < 0 || link >= ML353_TCP_LINK_MAX) {
        return;
    }
    if (s_links[link].fd >= 0) {
        (void)close(s_links[link].fd);
        s_links[link].fd = -1;
    }
    s_links[link].open = false;
    s_links[link].disconn = true;
}

static void links_reset(void)
{
    for (int i = 0; i < ML353_TCP_LINK_MAX; ++i) {
        link_close_locked(i);
        s_links[i].disconn = true;
    }
    s_pdp_ready = false;
    s_info.pdp_ready = false;
}

/* esp_modem URC 回调：命令模式下在 UART RX 任务上下文按行检查主动上报（非阻塞）。
 * 返回 ESP_OK 表示本段已消费（不再交 esp_modem 按 AT 应答解析），ESP_ERR_TIMEOUT 交由命令引擎处理。 */
static esp_err_t ml353_urc_cb(uint8_t *data, size_t len)
{
    if (data == NULL || len == 0) {
        return ESP_ERR_TIMEOUT;
    }
    if (data != s_urc_last_buf || len < s_urc_parsed_len) {
        s_urc_last_buf = data;
        s_urc_parsed_len = 0;
        s_urc_line_n = 0;
    }
    bool handled = false;
    for (size_t off = s_urc_parsed_len; off < len; ++off) {
        uint8_t c = data[off];
        if (c == '\r') {
            continue;
        }
        if (c == '\n') {
            if (s_urc_line_n > 0) {
                s_urc_line[s_urc_line_n] = '\0';
                if (strncmp((const char *)s_urc_line, "+MATREADY", 9) == 0) {
                    /* 模组自重启：UART AT 与 RNDIS 链路均失效，等待 USB 重新枚举与上层重初始化 */
                    links_reset();
                    s_info.ip[0] = '\0';
                    s_confirmed_sim_slot = -1;
                    ++s_generation;
                    ++s_urc_count;
                    s_info.generation = s_generation;
                    ESP_LOGW(TAG, "+MATREADY module restarted (gen=%lu)", (unsigned long)s_generation);
                    handled = true;
                }
                s_urc_line_n = 0;
            }
            continue;
        }
        if (s_urc_line_n < sizeof(s_urc_line) - 1) {
            s_urc_line[s_urc_line_n++] = c;
        } else {
            s_urc_line_n = 0;
        }
    }
    s_urc_parsed_len = len;
    return handled ? ESP_OK : ESP_ERR_TIMEOUT;
}

static void ml353_error_cb(esp_modem_terminal_error_t err)
{
    ESP_LOGW(TAG, "esp_modem terminal error: %d", (int)err);
    if (err == ESP_MODEM_TERMINAL_DEVICE_GONE) {
        links_reset();
        s_info.ip[0] = '\0';
        ++s_generation;
        s_info.generation = s_generation;
    }
}

/* 单调毫秒时钟（esp_timer 微秒转毫秒）：用于各类等待超时判断 */
static uint32_t ml353_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

/* 上报一条 AT 指令执行记录给已注册的追踪回调（cmd/rsp 允许为 NULL，时间取当前运行毫秒） */
static void at_trace(uint32_t seq, const char *cmd, const char *rsp, ml353_trace_result_t result)
{
    if (s_trace_cb == NULL) {
        return;
    }
    s_trace_cb(seq, (cmd != NULL) ? cmd : "", (rsp != NULL) ? rsp : "", result, ml353_now_ms());
}

/* ***************************** AT 应答行收集（esp_modem_command 回调） ***************************** */

/* 大小写无关前缀判断：部分 OneMO 固件（ML353A 等）会把错误文本单独成行返回，如 "unknown error" */
static bool at_line_starts_ci(const char *line, const char *prefix)
{
    if (line == NULL || prefix == NULL) {
        return false;
    }
    while (*prefix != '\0') {
        char a = *line++;
        char b = *prefix++;
        if (a >= 'A' && a <= 'Z') {
            a = (char)(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = (char)(b - 'A' + 'a');
        }
        if (a == '\0' || a != b) {
            return false;
        }
    }
    return true;
}

static esp_err_t at_collect_line_cb(uint8_t *data, size_t len)
{
    at_wait_ctx_t *ctx = s_at_ctx;
    if (ctx == NULL || data == NULL || len == 0) {
        return ESP_ERR_TIMEOUT;
    }
    if (data != ctx->last_buf || len < ctx->parsed_len) {
        ctx->last_buf = data;
        ctx->parsed_len = 0;
        ctx->line_n = 0;
    }

    for (size_t off = ctx->parsed_len; off < len; ++off) {
        uint8_t c = data[off];
        if (c == '\n') {
            size_t n = ctx->line_n;
            while (n && ctx->line[n - 1] == '\r') {
                --n;
            }
            ctx->line[n] = '\0';
            ctx->line_n = 0;
            if (n == 0) {
                continue;
            }
            if (ctx->rsp_used + (ctx->rsp_used ? 1U : 0U) + n >= ctx->rsp_cap) {
                ctx->overflow = true;
            } else {
                if (ctx->rsp_used) {
                    ctx->rsp[ctx->rsp_used++] = '\n';
                }
                memcpy(ctx->rsp + ctx->rsp_used, ctx->line, n);
                ctx->rsp_used += n;
                ctx->rsp[ctx->rsp_used] = '\0';
            }

            /* 行首尾空白裁剪后再判定，避免模组应答带尾随空格（如 "OK "）导致精确比较失败而空等超时 */
            char *line = ctx->line;
            while (*line == ' ' || *line == '\t') {
                ++line;
            }
            size_t line_len = strlen(line);
            while (line_len > 0 && (line[line_len - 1] == ' ' || line[line_len - 1] == '\t')) {
                line[--line_len] = '\0';
            }
            bool is_ok = (strcmp(line, "OK") == 0);
            bool is_err = (strcmp(line, "ERROR") == 0) ||
                          strncmp(line, "+CME ERROR:", 11) == 0 ||
                          strncmp(line, "+CMS ERROR:", 11) == 0 ||
                          strncmp(line, "NO CARRIER", 10) == 0 ||
                          /* ML353A 实测对不支持的指令/参数只回一行 "unknown error"（无 +CME ERROR 前缀），
                           * 若不识别会空等到整条命令超时（此前 MIPOPEN 报 ESP_ERR_TIMEOUT 的来源） */
                          at_line_starts_ci(line, "unknown error");
            if (is_err) {
                ctx->result = ML353_TRACE_FAIL;
                return ESP_FAIL;
            }
            if (is_ok) {
                ctx->got_ok = true;
            }
            if (ctx->pass != NULL && strstr(line, ctx->pass) != NULL) {
                ctx->got_pass = true;
            }
            bool pass_done = (ctx->pass == NULL) || ctx->got_pass;
            bool ok_done = !ctx->require_ok || ctx->got_ok;
            if (pass_done && ok_done) {
                ctx->result = ML353_TRACE_OK;
                return ESP_OK;
            }
            /* +MIPOPEN: <link>,1 等非 0 结果直接判失败，避免空等超时 */
            if (ctx->pass != NULL && ctx->fail_prefix != NULL && !ctx->got_pass &&
                strncmp(line, ctx->fail_prefix, strlen(ctx->fail_prefix)) == 0) {
                ctx->result = ML353_TRACE_FAIL;
                return ESP_FAIL;
            }
        } else if (!(c == '\r' && ctx->line_n == 0)) {
            if (ctx->line_n < sizeof(ctx->line) - 1) {
                ctx->line[ctx->line_n++] = (char)c;
                ctx->line[ctx->line_n] = '\0';
            }
        }
    }
    ctx->parsed_len = len;
    return ESP_ERR_TIMEOUT;
}

/* 经 esp_modem DTE 执行一条 AT 指令；cmd==NULL 时仅等待后续应答行（不写串口） */
static esp_err_t at_exec_locked(const char *cmd, char *response, size_t size,
                                const char *pass, const char *fail_prefix,
                                bool require_ok, uint32_t timeout_ms)
{
    if (s_dce == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (response != NULL) {
        response[0] = '\0';
    }

    at_wait_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.rsp = s_at_rsp_buf;
    ctx.rsp_cap = sizeof(s_at_rsp_buf);
    ctx.rsp[0] = '\0';
    ctx.pass = pass;
    ctx.fail_prefix = fail_prefix;
    ctx.require_ok = require_ok;
    ctx.result = ML353_TRACE_TIMEOUT;

    char tx[ML353_UART_TX_MAX];
    const char *to_send = "";
    if (cmd != NULL && cmd[0] != '\0') {
        size_t len = strlen(cmd);
        if (len + 1 >= sizeof(tx)) {
            return ESP_ERR_INVALID_SIZE;
        }
        memcpy(tx, cmd, len);
        tx[len] = '\r';
        tx[len + 1] = '\0';
        to_send = tx;
    }

    uint32_t seq = ++s_at_seq;
    /* 每条命令从干净的 URC 行状态开始，避免上一条命令的残留字节误导 +MATREADY 检测 */
    urc_parser_reset();
    s_at_ctx = &ctx;
    esp_err_t ret = esp_modem_command(s_dce, to_send, at_collect_line_cb, timeout_ms);
    s_at_ctx = NULL;

    if (ret == ESP_OK && ctx.overflow) {
        ret = ESP_ERR_INVALID_SIZE;
    }
    /* 无论成功失败都回填应答原文：+CME ERROR: 10（SIM not inserted）等错误码需供选卡逻辑判读 */
    if (response != NULL && size > 0) {
        snprintf(response, size, "%s", ctx.rsp);
    }
    at_trace(seq, (cmd && cmd[0]) ? cmd : "(wait-rsp)", ctx.rsp, ctx.result);
    if (ret == ESP_ERR_TIMEOUT) {
        /* 超时诊断：区分“完全无应答”(rsp_used=0) 与“收到应答但未识别出 OK”(rsp 有内容) */
        char dbg[120];
        snprintf(dbg, sizeof(dbg), "%s", ctx.rsp);
        for (char *q = dbg; *q != '\0'; ++q) {
            if (*q == '\r' || *q == '\n') {
                *q = ' ';
            }
        }
        ESP_LOGW(TAG, "AT %s timeout: parsed=%u rsp_used=%u rsp=\"%s\"",
                 (cmd && cmd[0]) ? cmd : "(wait-rsp)", (unsigned)ctx.parsed_len,
                 (unsigned)ctx.rsp_used, dbg);
    }
    return ret;
}

static esp_err_t wait_at_locked(unsigned attempts)
{
    for (unsigned i = 0; i < attempts; ++i) {
        esp_err_t ret = esp_modem_sync(s_dce);
        if (ret != ESP_ERR_TIMEOUT) {
            at_trace(++s_at_seq, "AT", "sync", ret == ESP_OK ? ML353_TRACE_OK : ML353_TRACE_FAIL);
            return ret;
        }
        at_trace(++s_at_seq, "AT", "timeout", ML353_TRACE_TIMEOUT);
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    return ESP_ERR_TIMEOUT;
}

static esp_err_t at_retry_locked(const char *cmd, unsigned attempts)
{
    esp_err_t ret = ESP_ERR_TIMEOUT;
    for (unsigned i = 0; i < attempts; ++i) {
        ret = at_exec_locked(cmd, NULL, 0, NULL, NULL, true, ML353_AT_TIMEOUT_MS);
        if (ret == ESP_OK) {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    return ret;
}

/* 提取第一个双引号串或数字串（跳过 +CGMM:、+ICCID:、+CCLK: 等 AT 应答前缀） */
static void at_first_token(const char *rsp, char *out, size_t out_size)
{
    if (out == NULL || out_size == 0) {
        return;
    }
    out[0] = '\0';
    if (rsp == NULL) {
        return;
    }
    const char *p = rsp;
    while (*p == ' ' || *p == '\r' || *p == '\n' || *p == '"') {
        ++p;
    }
    if (*p == '+' || *p == '*') {
        const char *colon = strchr(p, ':');
        if (colon != NULL) {
            p = colon + 1;
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == '"') {
                ++p;
            }
        }
    }
    size_t n = 0;
    while (*p && *p != '"' && *p != '\r' && *p != '\n' && *p != ' ' && n < out_size - 1) {
        out[n++] = *p++;
    }
    out[n] = '\0';
}

static void cache_string_info_locked(const char *cmd, char *dest, size_t dest_size, bool digits_only)
{
    char rsp[160];
    if (at_exec_locked(cmd, rsp, sizeof(rsp), NULL, NULL, true, 1500) != ESP_OK) {
        return;
    }
    char tok[80];
    at_first_token(rsp, tok, sizeof(tok));
    if (tok[0] == '\0') {
        return;
    }
    if (digits_only) {
        size_t n = 0;
        for (size_t i = 0; tok[i] && n < dest_size - 1; ++i) {
            if (tok[i] >= '0' && tok[i] <= '9') {
                dest[n++] = tok[i];
            }
        }
        dest[n] = '\0';
    } else {
        snprintf(dest, dest_size, "%.39s", tok);
    }
}

/* ***************************** 初始化、SIM 卡与开关机 ***************************** */

esp_err_t ml353_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }

    static StaticSemaphore_t lock_storage;
    static bool s_hw_prepared = false;
    esp_err_t ret;

    /* GPIO、锁与流缓冲只做一次：失败重试时若重复 gpio_config 会触发 esp_gpio_reserve 冲突告警，
     * 并反复拉电平重启模组供电；uart driver 冲突同理。 */
    if (!s_hw_prepared) {
        s_lock = xSemaphoreCreateRecursiveMutexStatic(&lock_storage);
        if (s_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
        gpio_config_t pins = {
            .pin_bit_mask = (1ULL << ML353_PWRKEY_GPIO) | (1ULL << ML353_RESET_GPIO) | (1ULL << ML353_CTRL_GPIO),
            .mode = GPIO_MODE_OUTPUT,
        };
        ret = gpio_config(&pins);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Control GPIO init failed: %s", esp_err_to_name(ret));
            return ret;
        }
        (void)gpio_set_level(ML353_PWRKEY_GPIO, 0);
        (void)gpio_set_level(ML353_RESET_GPIO, 0);
        /* 首次上电先断电再恢复，保证模组从确定的下电状态开始（避免热复位残留上次会话状态） */
        (void)gpio_set_level(ML353_CTRL_GPIO, !ML353_CTRL_ON_LEVEL);
        vTaskDelay(pdMS_TO_TICKS(1000));
        (void)gpio_set_level(ML353_CTRL_GPIO, ML353_CTRL_ON_LEVEL);
        vTaskDelay(pdMS_TO_TICKS(ML353_POWER_STABLE_MS));

        for (int i = 0; i < ML353_TCP_LINK_MAX; ++i) {
            s_links[i].fd = -1;
            s_links[i].open = false;
            s_links[i].disconn = false;
        }
        s_hw_prepared = true;
    }

    esp_modem_dte_config_t dte_cfg = ESP_MODEM_DTE_DEFAULT_CONFIG();
    dte_cfg.dte_buffer_size = ML353_DTE_BUFFER_SIZE;
    dte_cfg.task_stack_size = 4096;
    dte_cfg.task_priority = 12;
    dte_cfg.uart_config.port_num = ML353_UART_NUM;
    dte_cfg.uart_config.baud_rate = ML353_BAUD_RATE;
    dte_cfg.uart_config.tx_io_num = ML353_TX_GPIO;
    dte_cfg.uart_config.rx_io_num = ML353_RX_GPIO;
    dte_cfg.uart_config.rts_io_num = UART_PIN_NO_CHANGE;
    dte_cfg.uart_config.cts_io_num = UART_PIN_NO_CHANGE;
    dte_cfg.uart_config.rx_buffer_size = 16384;
    dte_cfg.uart_config.tx_buffer_size = 4096;
    dte_cfg.uart_config.event_queue_size = 30;
    dte_cfg.uart_config.flow_control = ESP_MODEM_FLOW_CONTROL_NONE;
    dte_cfg.uart_config.source_clk = ESP_MODEM_DEFAULT_UART_CLK;

    /* esp_modem 2.x 的 Netif 构造函数会无条件注册 IP_EVENT 到默认事件循环（C++ 异常，失败即 abort），
     * 因此调用 esp_modem_new 前必须保证默认事件循环已存在。s_modem_netif 仅用于满足 DCE 构造参数，
     * RNDIS 数据通道由 ml353_rndis.c 独立管理，本驱动绝不调用 esp_modem_set_mode(DATA)。 */
    ret = esp_netif_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_init failed: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_event_loop_create_default failed: %s", esp_err_to_name(ret));
        return ret;
    }
    if (s_modem_netif == NULL) {
        esp_netif_config_t ppp_cfg = ESP_NETIF_DEFAULT_PPP();
        s_modem_netif = esp_netif_new(&ppp_cfg);
        if (s_modem_netif == NULL) {
            ESP_LOGE(TAG, "esp_netif_new for esp_modem failed");
            return ESP_ERR_NO_MEM;
        }
    }

    esp_modem_dce_config_t dce_cfg = ESP_MODEM_DCE_DEFAULT_CONFIG(ML353_APN_DEFAULT);
    s_dce = esp_modem_new(&dte_cfg, &dce_cfg, s_modem_netif);
    if (s_dce == NULL) {
        ESP_LOGE(TAG, "esp_modem_new failed");
        return ESP_FAIL;
    }
    ret = esp_modem_set_urc(s_dce, ml353_urc_cb);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_modem_set_urc failed: %s", esp_err_to_name(ret));
        esp_modem_destroy(s_dce);
        s_dce = NULL;
        return ret;
    }
    (void)esp_modem_set_error_cb(s_dce, ml353_error_cb);

    /* USB RNDIS 网卡初始化（内部幂等）：失败不影响 UART AT 可用性，便于实板通过 shell 排查 */
    esp_err_t rndis_ret = ml353_rndis_init();
    if (rndis_ret != ESP_OK) {
        ESP_LOGW(TAG, "ml353_rndis_init failed at boot: %s (will retry on dial)", esp_err_to_name(rndis_ret));
    }

    urc_parser_reset();
    links_reset();
    s_inited = true;
    ESP_LOGI(TAG, "esp_modem AT ready on UART%d (GPIO%d/GPIO%d); data plane: USB RNDIS (OTG1 FS GPIO26/27)",
             (int)ML353_UART_NUM, (int)ML353_TX_GPIO, (int)ML353_RX_GPIO);
    return ESP_OK;
}

/* CPIN 查询得到的 SIM 状态（三态，便于区分“卡不存在”与“卡未就绪/应答延迟”） */
typedef enum
{
    SIM_CPIN_ABSENT = 0,        /* +CME ERROR: SIM not inserted / +CME ERROR: 10，明确无卡 */
    SIM_CPIN_NOT_READY,         /* 卡已插入但未 READY（如 SIM PIN、仍在读卡）或瞬时无效应答 */
    SIM_CPIN_READY              /* +CPIN: READY */
} sim_cpin_state_t;

/* 单次 AT+CPIN? 查询 SIM 是否存在/就绪，并把模组应答原文带出（调用时已持有 s_lock） */
static sim_cpin_state_t sim_query_cpin_locked(char *rsp_out, size_t rsp_size)
{
    char rsp[96];
    esp_err_t ret = at_exec_locked("AT+CPIN?", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS);
    if (rsp_out != NULL && rsp_size > 0) {
        snprintf(rsp_out, rsp_size, "%s", rsp);
    }
    if (strstr(rsp, "SIM not inserted") != NULL || strstr(rsp, "+CME ERROR: 10") != NULL) {
        return SIM_CPIN_ABSENT;
    }
    if (ret == ESP_OK && strstr(rsp, "+CPIN: READY") != NULL) {
        return SIM_CPIN_READY;
    }
    return SIM_CPIN_NOT_READY;
}

/* 确保协议栈处于 CFUN=1：模组冷启动后默认 CFUN=5（最小功能，射频关闭无法驻网）；
 * ML353A 执行 AT+CFUN=1 需等射频/协议栈初始化完成才回 OK，耗时可能超过 2s，故用独立长超时（已持有 s_lock） */
static esp_err_t sim_ensure_cfun1_locked(void)
{
    char buf[96];
    esp_err_t ret = at_exec_locked("AT+CFUN?", buf, sizeof(buf), NULL, NULL, true, ML353_AT_TIMEOUT_MS);
    if (ret == ESP_OK && strstr(buf, "+CFUN: 1") != NULL) {
        return ESP_OK;
    }
    ret = at_exec_locked("AT+CFUN=1", NULL, 0, NULL, NULL, true, ML353_CFUN_TIMEOUT_MS);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "AT+CFUN=1 enabled");
    } else {
        ESP_LOGW(TAG, "AT+CFUN=1 failed/timeout (%s)", esp_err_to_name(ret));
    }
    return ret;
}

/* 切换卡槽：仅在模组当前卡槽与目标不同时才发 AT*SELECTSIMSLOT，随后尽力使能 CFUN=1；
 * CFUN=1 结果不作为选卡失败，交由后续 CPIN 轮询/业务步骤继续判定与重试（调用时已持有 s_lock） */
static esp_err_t sim_switch_slot_locked(int slot)
{
    char buf[128];
    char cmd[40];
    int current = -1;

    esp_err_t ret = at_exec_locked("AT*SELECTSIMSLOT?", buf, sizeof(buf), NULL, NULL, true, ML353_AT_TIMEOUT_MS);
    if (ret == ESP_OK) {
        const char *p = strstr(buf, "SELECTUSIM:");
        if (p != NULL) {
            (void)sscanf(p, "SELECTUSIM: %d", &current);
        }
    }
    if (current != slot) {
        (void)at_exec_locked("AT+CFUN=0", NULL, 0, NULL, NULL, true, ML353_AT_TIMEOUT_MS);
        snprintf(cmd, sizeof(cmd), "AT*SELECTSIMSLOT=%d", slot);
        ret = at_retry_locked(cmd, 3);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "select SIM slot %d failed: %s", slot, esp_err_to_name(ret));
            return ret;
        }
        ESP_LOGI(TAG, "SIM slot switched to %d", slot);
    }
    s_info.sim_slot = slot;
    (void)sim_ensure_cfun1_locked();
    return ESP_OK;
}

/* 驻留卡槽后仅用 AT+CPIN? 轮询等待就绪：绝不切换卡槽、不发 CFUN=5（调用时已持有 s_lock） */
static esp_err_t sim_wait_cpin_locked(int slot, uint32_t timeout_ms)
{
    uint32_t start = ml353_now_ms();
    int poll = 0;
    while ((ml353_now_ms() - start) < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(ML353_SIM_WAIT_POLL_MS));
        char rsp[96];
        sim_cpin_state_t st = sim_query_cpin_locked(rsp, sizeof(rsp));
        ++poll;
        if (st == SIM_CPIN_READY) {
            ESP_LOGI(TAG, "SIM slot %d ready (CPIN, poll %d)", slot, poll);
            return ESP_OK;
        }
        if ((poll % 5) == 1) {
            ESP_LOGW(TAG, "SIM slot %d CPIN not ready (poll %d): %s", slot, poll, rsp);
        }
        if (st == SIM_CPIN_NOT_READY && (poll % 3) == 0) {
            /* 模组可能仍停在 CFUN=5（读卡已插入但未使能协议栈）：补发 CFUN=1 再继续轮询 */
            (void)sim_ensure_cfun1_locked();
        }
    }
    return ESP_ERR_TIMEOUT;
}

/* 用 AT+CPIN? 短窗口判断 SIM1 是否存在（卡槽须已切到 SIM1，调用时已持有 s_lock） */
static bool sim_probe_sim1_by_cpin_locked(void)
{
    int absent_hits = 0;
    for (int attempt = 1; attempt <= ML353_SIM_PROBE_ATTEMPTS; ++attempt) {
        vTaskDelay(pdMS_TO_TICKS(ML353_SIM_PROBE_DELAY_MS));
        char rsp[96];
        sim_cpin_state_t st = sim_query_cpin_locked(rsp, sizeof(rsp));
        if (st == SIM_CPIN_READY || strstr(rsp, "+CPIN:") != NULL) {
            ESP_LOGI(TAG, "SIM1 (slot 0, external) present by CPIN: %s", rsp);
            return true;
        }
        if (st == SIM_CPIN_ABSENT && ++absent_hits >= 2) {
            ESP_LOGI(TAG, "SIM1 (slot 0) confirmed absent by CPIN: %s", rsp);
            return false;
        }
        ESP_LOGW(TAG, "SIM1 CPIN probe %d/%d: %s", attempt, ML353_SIM_PROBE_ATTEMPTS, rsp);
    }
    return false;
}

/* 双卡自动选择（仅冷启动/复位或手动调用）：CPIN 先查 SIM1，不存在则切一次 SIM2 并驻留；
 * 此后无论 SIM2 是否插卡都只查 CPIN，绝不切回 SIM1。返回驻留卡槽或 -1（切槽指令失败） */
static int sim_auto_select_locked(void)
{
    if (sim_switch_slot_locked(ML353_SIM_SLOT_SIM1) != ESP_OK) {
        return -1;
    }
    if (sim_probe_sim1_by_cpin_locked()) {
        ESP_LOGI(TAG, "Use SIM1 (external plug-in card, USIM0)");
        s_confirmed_sim_slot = ML353_SIM_SLOT_SIM1;
    } else {
        ESP_LOGW(TAG, "SIM1 not present by CPIN, switch once to SIM2 (onboard, USIM1) and stay");
        if (sim_switch_slot_locked(ML353_SIM_SLOT_SIM2) != ESP_OK) {
            return -1;
        }
        s_confirmed_sim_slot = ML353_SIM_SLOT_SIM2;
    }
    s_info.sim_slot = s_confirmed_sim_slot;
    (void)sim_wait_cpin_locked(s_confirmed_sim_slot, ML353_SIM_WAIT_READY_MS);
    return s_confirmed_sim_slot;
}

/* 解析 AT+MDIALUPCFG="mode" 查询应答：+MDIALUPCFG: "mode",<n>（0=RNDIS，1=ECM），成功解析返回 true */
static bool rndis_parse_mdialup_mode(const char *rsp, int *mode_out)
{
    if (rsp == NULL || mode_out == NULL) {
        return false;
    }
    const char *line = strstr(rsp, "+MDIALUPCFG:");
    if (line == NULL) {
        return false;
    }
    const char *colon = strchr(line, ':');
    if (colon == NULL) {
        return false;
    }
    const char *comma = strchr(colon + 1, ',');
    if (comma == NULL) {
        return false;
    }
    char *end = NULL;
    long m = strtol(comma + 1, &end, 10);
    if (end == comma + 1) {
        return false;
    }
    *mode_out = (int)m;
    return true;
}

/* 解析 AT+QCFG="usbnet" 查询应答：+QCFG: "usbnet",<n>（3=RNDIS，1=ECM） */
static bool rndis_parse_qcfg_usbnet(const char *rsp, int *net_out)
{
    if (rsp == NULL || net_out == NULL) {
        return false;
    }
    const char *p = strstr(rsp, "\"usbnet\"");
    if (p == NULL) {
        return false;
    }
    const char *comma = strchr(p, ',');
    if (comma == NULL) {
        return false;
    }
    char *end = NULL;
    long v = strtol(comma + 1, &end, 10);
    if (end == comma + 1) {
        return false;
    }
    *net_out = (int)v;
    return true;
}

/* 硬复位模组电源并等待 AT 就绪（切 USB 模式后必须重启模组才生效，沿用 V2.16 断电上电+PWRKEY 流程）。
 * 调用时已持有 s_lock。返回 ESP_OK 表示模组重启后 AT 已恢复。 */
static esp_err_t ml353_rndis_reboot_module_locked(void)
{
    (void)gpio_set_level(ML353_PWRKEY_GPIO, 0);
    (void)gpio_set_level(ML353_CTRL_GPIO, !ML353_CTRL_ON_LEVEL);
    vTaskDelay(pdMS_TO_TICKS(1000));
    (void)gpio_set_level(ML353_CTRL_GPIO, ML353_CTRL_ON_LEVEL);
    vTaskDelay(pdMS_TO_TICKS(ML353_POWER_STABLE_MS));
    ESP_LOGI(TAG, "RNDIS mode switch: 4G_CTRL power cycle + PWRKEY pulse on GPIO%d", (int)ML353_PWRKEY_GPIO);
    esp_err_t ret = gpio_set_level(ML353_PWRKEY_GPIO, 1);
    if (ret == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(ML353_PWRKEY_MS));
        ret = gpio_set_level(ML353_PWRKEY_GPIO, 0);
    }
    if (ret == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(500));
        ret = wait_at_locked(30);
    }
    if (ret == ESP_OK) {
        (void)esp_modem_set_echo(s_dce, false);
        (void)at_exec_locked("AT+CMEE=2", NULL, 0, NULL, NULL, true, ML353_AT_TIMEOUT_MS);
    }
    s_confirmed_sim_slot = -1;      /* 模组已重启，卡槽确认状态作废，交由上层重新选卡 */
    links_reset();
    urc_parser_reset();
    return ret;
}

/* 检查并确保模组 USB 网卡处于 RNDIS 模式（0=MDIALUPCFG / 3=QCFG usbnet）。
 * 若模组当前不是 RNDIS，则写入 RNDIS 配置并断电重启模组、回读校验。
 * 返回 1 = 已发生模式切换并重启且校验通过；0 = 原本已是 RNDIS 或未发生重启；
 *      -1 = 配置/重启/回读失败（fail-open，上层仍继续 SIM 流程以保留 AT 诊断能力）。
 * 调用时已持有 s_lock。 */
static int ml353_rndis_ensure_mode_locked(void)
{
    char rsp[192];
    int mode = -1;

    /* 方案 A：OneMO USB 拨号配置 AT+MDIALUPCFG：
     * - "mode"=0：USB 网卡协议为 RNDIS
     * - "workmode"=1：网卡模式（模组直接把蜂窝 PDP IP 桥接给 RNDIS DHCP；ML353A 实测 workmode=0 路由模式下
     *   模组仅回环组播帧、DHCP 服务不应答，平台无法连接；workmode=1 已实板验证 DHCP 拿蜂窝 IP 并连通平台 TCP）
     */
    int workmode = -1;
    bool q_mode_ok = false, q_wm_ok = false;
    esp_err_t ret = at_exec_locked("AT+MDIALUPCFG=\"mode\"", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS);
    if (ret == ESP_OK) {
        q_mode_ok = rndis_parse_mdialup_mode(rsp, &mode);
    }
    if (q_mode_ok) {
        ret = at_exec_locked("AT+MDIALUPCFG=\"workmode\"", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS);
        if (ret == ESP_OK) {
            const char *p = strstr(rsp, "\"workmode\"");
            const char *comma = (p != NULL) ? strchr(p, ',') : NULL;
            if (comma != NULL) {
                char *end = NULL;
                long wm = strtol(comma + 1, &end, 10);
                if (end != comma + 1) {
                    workmode = (int)wm;
                    q_wm_ok = true;
                }
            }
        }
    }
    if (q_mode_ok && q_wm_ok) {
        ESP_LOGI(TAG, "MDIALUPCFG query: mode=%d (0=RNDIS), workmode=%d (1=NIC mode)", mode, workmode);
        if (mode == 0 && workmode == 1) {
            return 0;               /* 已是 RNDIS 网卡模式，无需重启 */
        }
        if (mode != 0) {
            ret = at_exec_locked("AT+MDIALUPCFG=\"mode\",0", rsp, sizeof(rsp), NULL, NULL, true, 5000);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "set AT+MDIALUPCFG=\"mode\",0 failed: %s rsp=\"%s\"", esp_err_to_name(ret), rsp);
                return -1;
            }
        }
        if (workmode != 1) {
            ret = at_exec_locked("AT+MDIALUPCFG=\"workmode\",1", rsp, sizeof(rsp), NULL, NULL, true, 5000);
            if (ret != ESP_OK) {
                ESP_LOGE(TAG, "set AT+MDIALUPCFG=\"workmode\",1 failed: %s rsp=\"%s\"", esp_err_to_name(ret), rsp);
                return -1;
            }
        }
        ESP_LOGI(TAG, "MDIALUPCFG set RNDIS(0) + workmode(1) OK, rebooting module to take effect ...");
        if (ml353_rndis_reboot_module_locked() != ESP_OK) {
            ESP_LOGE(TAG, "module reboot after RNDIS mode set timed out on AT");
            return -1;
        }
        for (int i = 0; i < 15; ++i) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            int m_now = -1, wm_now = -1;
            bool ok_m = (at_exec_locked("AT+MDIALUPCFG=\"mode\"", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS) == ESP_OK &&
                         rndis_parse_mdialup_mode(rsp, &m_now));
            bool ok_w = false;
            if (ok_m && at_exec_locked("AT+MDIALUPCFG=\"workmode\"", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS) == ESP_OK) {
                const char *p = strstr(rsp, "\"workmode\"");
                const char *comma = (p != NULL) ? strchr(p, ',') : NULL;
                if (comma != NULL) {
                    char *end = NULL;
                    long wm = strtol(comma + 1, &end, 10);
                    if (end != comma + 1) {
                        wm_now = (int)wm;
                        ok_w = true;
                    }
                }
            }
            if (ok_m && ok_w && m_now == 0 && wm_now == 1) {
                ESP_LOGI(TAG, "RNDIS mode verified after reboot (mode=0, workmode=1)");
                return 1;
            }
        }
        ESP_LOGE(TAG, "RNDIS mode/workmode verify failed after reboot (initial mode=%d, workmode=%d)", mode, workmode);
        return -1;
    }

    /* 方案 B：AT+QCFG="usbnet"（3=RNDIS，1=ECM） */
    mode = -1;
    ret = at_exec_locked("AT+QCFG=\"usbnet\"", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS);
    if (ret == ESP_OK && rndis_parse_qcfg_usbnet(rsp, &mode)) {
        ESP_LOGI(TAG, "QCFG usbnet query: %d (3=RNDIS, 1=ECM)", mode);
        if (mode == 3) {
            return 0;
        }
        ret = at_exec_locked("AT+QCFG=\"usbnet\",3", rsp, sizeof(rsp), NULL, NULL, true, 5000);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "set AT+QCFG=\"usbnet\",3 failed: %s rsp=\"%s\"", esp_err_to_name(ret), rsp);
            return -1;
        }
        if (ml353_rndis_reboot_module_locked() != ESP_OK) {
            return -1;
        }
        for (int i = 0; i < 15; ++i) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            mode = -1;
            if (at_exec_locked("AT+QCFG=\"usbnet\"", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS) == ESP_OK &&
                rndis_parse_qcfg_usbnet(rsp, &mode) && mode == 3) {
                ESP_LOGI(TAG, "QCFG usbnet RNDIS(3) verified after reboot");
                return 1;
            }
        }
        return -1;
    }

    ESP_LOGW(TAG, "Module rejected MDIALUPCFG/QCFG usbnet queries (%s); keep current USB mode and probe RNDIS IAD",
             esp_err_to_name(ret));
    return 0;
}

static esp_err_t start_or_reset(bool reset)
{
    if (!s_inited || xSemaphoreTakeRecursive(s_lock, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = reset ? ESP_ERR_TIMEOUT : wait_at_locked(4);
    bool cold_start = reset || (ret == ESP_ERR_TIMEOUT); /* 本次是否打了 PWRKEY/RESET，需重新探测卡槽 */
    if (ret == ESP_ERR_TIMEOUT) {
        /* 模组可能仍在上一会话（PPP 数据态/异常 AT 态）或尚未上电：先断电再上电做硬复位，
         * 再按 PWRKEY 脉冲开机（模组已上电时单发 PWRKEY 只会把电源翻转关闭，无法恢复） */
        (void)gpio_set_level(ML353_PWRKEY_GPIO, 0);
        (void)gpio_set_level(ML353_CTRL_GPIO, !ML353_CTRL_ON_LEVEL);
        vTaskDelay(pdMS_TO_TICKS(1000));
        (void)gpio_set_level(ML353_CTRL_GPIO, ML353_CTRL_ON_LEVEL);
        vTaskDelay(pdMS_TO_TICKS(ML353_POWER_STABLE_MS));
        gpio_num_t pin = reset ? ML353_RESET_GPIO : ML353_PWRKEY_GPIO;
        ESP_LOGI(TAG, "%s pulse on GPIO%d (after 4G_CTRL power cycle)", reset ? "RESET" : "PWRKEY", pin);
        ret = gpio_set_level(pin, 1);
        if (ret == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(reset ? ML353_RESET_MS : ML353_PWRKEY_MS));
            ret = gpio_set_level(pin, 0);
        }
        if (ret == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(500));
            ret = wait_at_locked(30);
        }
    }
    if (ret == ESP_OK) {
        ret = esp_modem_set_echo(s_dce, false);
        at_trace(++s_at_seq, "ATE0", "echo-off", ret == ESP_OK ? ML353_TRACE_OK : ML353_TRACE_FAIL);
    }
    if (ret == ESP_OK) {
        (void)at_exec_locked("AT+CMEE=2", NULL, 0, NULL, NULL, true, ML353_AT_TIMEOUT_MS);
        /* RNDIS 数据面：先确保模组 USB 处于 RNDIS 模式；若切模式触发重启，按冷启动重新选卡 */
        int rndis_mode_rc = ml353_rndis_ensure_mode_locked();
        if (rndis_mode_rc > 0) {
            cold_start = true;
        } else if (rndis_mode_rc < 0) {
            ESP_LOGW(TAG, "RNDIS mode ensure failed, continue SIM bringup for diagnostics");
        }
        if (!cold_start && s_confirmed_sim_slot >= 0) {
            /* 模组在线且卡槽已选定：驻留当前卡槽只查 AT+CPIN?，绝不重探或切回 SIM1；
             * CPIN 未 READY 不算选卡失败，交由 gsm 第 4 步 SIM_READY 继续轮询展示 */
            ESP_LOGI(TAG, "Stay on SIM slot %d, polling CPIN only (no slot switch)", s_confirmed_sim_slot);
            (void)sim_ensure_cfun1_locked();
            (void)sim_wait_cpin_locked(s_confirmed_sim_slot, ML353_SIM_WAIT_READY_MS);
            ret = ESP_OK;
        } else if (s_sim_pref >= 0) {
            /* Web 手动指定了首选卡槽：冷启动/复位/模组自重启后直接切到该槽并驻留，不做 SIM1 探测/自动回退 */
            ESP_LOGI(TAG, "Manual SIM preference slot %d (%s)", s_sim_pref,
                     s_sim_pref == ML353_SIM_SLOT_SIM1 ? "SIM1 external USIM0" : "SIM2 onboard USIM1");
            ret = sim_switch_slot_locked(s_sim_pref);
            if (ret == ESP_OK) {
                s_confirmed_sim_slot = s_sim_pref;
                s_info.sim_slot = s_sim_pref;
                (void)sim_wait_cpin_locked(s_sim_pref, ML353_SIM_WAIT_READY_MS);
            } else {
                ESP_LOGE(TAG, "select preferred SIM slot %d failed: %s", s_sim_pref, esp_err_to_name(ret));
                ret = ESP_ERR_TIMEOUT;
            }
        } else {
            ret = (sim_auto_select_locked() < 0) ? ESP_ERR_TIMEOUT : ESP_OK;
        }
    }
    if (ret == ESP_OK) {
        /* 缓存模组静态信息，供 Web 流程页只读展示，避免 httpd 线程并发下发 AT */
        cache_string_info_locked("AT+CGMM", s_info.model, sizeof(s_info.model), false);
        cache_string_info_locked("AT+CGMR", s_info.firmware, sizeof(s_info.firmware), false);
        cache_string_info_locked("AT*ICCID?", s_info.ccid, sizeof(s_info.ccid), true);
        cache_string_info_locked("AT+CGSN", s_info.imei, sizeof(s_info.imei), true);
        cache_string_info_locked("AT+CCLK?", s_info.cclk, sizeof(s_info.cclk), false);
    }
    if (reset || ret == ESP_OK) {
        links_reset();
        urc_parser_reset();
        ++s_generation;
        if (reset) {
            ++s_reset_count;
        }
        s_info.generation = s_generation;
        s_info.reset_count = s_reset_count;
    }
    xSemaphoreGiveRecursive(s_lock);
    return ret;
}

esp_err_t ml353_start(void)
{
    (void)ml353_tcp_close_all();             /* 关闭残留 link socket（不切换 UART 模式） */
    return start_or_reset(false);
}

esp_err_t ml353_reset(void)
{
    (void)ml353_tcp_close_all();
    return start_or_reset(true);
}

esp_err_t ml353_select_sim(int slot)
{
    if (slot != ML353_SIM_SLOT_SIM1 && slot != ML353_SIM_SLOT_SIM2) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_inited || xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(30000)) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = sim_switch_slot_locked(slot);
    if (ret == ESP_OK) {
        s_confirmed_sim_slot = slot; /* 手动指定后同样驻留该槽，重试只查 CPIN */
        (void)sim_wait_cpin_locked(slot, ML353_SIM_WAIT_READY_MS);
    }
    xSemaphoreGiveRecursive(s_lock);
    return ret;
}

int ml353_auto_select_sim(void)
{
    if (!s_inited || xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(60000)) != pdTRUE) {
        return -1;
    }
    int slot = sim_auto_select_locked();
    xSemaphoreGiveRecursive(s_lock);
    return slot;
}

int ml353_get_sim_slot(void)
{
    return s_info.sim_slot;
}

void ml353_set_sim_pref(int slot)
{
    if (slot != ML353_SIM_SLOT_SIM1 && slot != ML353_SIM_SLOT_SIM2) {
        slot = -1;
    }
    s_sim_pref = slot;
}

int ml353_get_sim_pref(void)
{
    return s_sim_pref;
}

esp_err_t ml353_at(const char *cmd, char *response, size_t size, uint32_t timeout_ms)
{
    if (cmd == NULL || strncasecmp(cmd, "AT", 2) != 0 || strpbrk(cmd, "\r\n") ||
        (response == NULL) != (size == 0) || timeout_ms == 0 || timeout_ms > INT32_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_inited || xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(timeout_ms + 1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t ret = at_exec_locked(cmd, response, size, NULL, NULL, true, timeout_ms);
    xSemaphoreGiveRecursive(s_lock);
    return ret;
}

esp_err_t ml353_sim_ready(bool *ready, char *out, size_t size)
{
    if (ready == NULL || (out == NULL) != (size == 0) || s_dce == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *ready = false;
    if (out != NULL) {
        out[0] = '\0';
    }
    if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(ML353_AT_TIMEOUT_MS + 1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    char rsp[128];
    esp_err_t ret = at_exec_locked("AT+CPIN?", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS);
    if (out != NULL) {
        snprintf(out, size, "%s", rsp);
    }
    *ready = (ret == ESP_OK && strstr(rsp, "+CPIN: READY") != NULL);
    xSemaphoreGiveRecursive(s_lock);
    return ret;
}

esp_err_t ml353_get_signal(int *rssi, int *ber)
{
    if ((rssi == NULL && ber == NULL) || s_dce == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(ML353_AT_TIMEOUT_MS + 1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    int r = 99, b = 99;
    esp_err_t ret = esp_modem_get_signal_quality(s_dce, &r, &b);
    if (ret == ESP_OK) {
        if (rssi != NULL) {
            *rssi = r;
        }
        if (ber != NULL) {
            *ber = b;
        }
        s_info.csq = r;
        s_info.ber = b;
        at_trace(++s_at_seq, "AT+CSQ", "OK", ML353_TRACE_OK);
    } else {
        /* 失败时补读一次原文，把模组实际应答带入 AT 日志与串口便于排障 */
        char rsp[96] = {0};
        (void)at_exec_locked("AT+CSQ", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS);
        ESP_LOGW(TAG, "AT+CSQ failed: ret=%s rsp=\"%s\"", esp_err_to_name(ret), rsp);
        s_info.csq = 99;
        s_info.ber = 99;
    }
    xSemaphoreGiveRecursive(s_lock);
    return ret;
}

esp_err_t ml353_get_registration(int *stat)
{
    if (stat == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    char buf[160];
    esp_err_t ret = ml353_at("AT+CEREG?", buf, sizeof(buf), ML353_AT_TIMEOUT_MS);
    if (ret != ESP_OK) {
        return ret;
    }
    const char *line = buf;
    while ((line = strstr(line, "+CEREG:")) != NULL) {
        int mode, status;
        line += strlen("+CEREG:");
        if (sscanf(line, " %d , %d", &mode, &status) == 2 && mode >= 0 && mode <= 5 &&
            status >= 0 && status <= 10) {
            *stat = status;
            s_info.cereg = status;
            return ESP_OK;
        }
    }
    return ESP_ERR_INVALID_RESPONSE;
}

/* ***************************** PDP 与 AT Socket 接口 ***************************** */

/* 解析 AT+CGACT? 应答中指定 cid 的激活状态，返回 1/0，未找到 -1 */
static int cgact_state_of(const char *rsp, int cid)
{
    if (rsp == NULL) {
        return -1;
    }
    const char *p = rsp;
    while ((p = strstr(p, "+CGACT:")) != NULL) {
        int c = -1;
        int st = -1;
        if (sscanf(p, "+CGACT: %d,%d", &c, &st) == 2 && c == cid) {
            return st;
        }
        p += 7;
    }
    return -1;
}

/* 从 AT+CGPADDR=1 应答中提取 IPv4（兼容 +CGPADDR: 1,"1.2.3.4" 与 +CGPADDR: 1,1.2.3.4） */
static bool cgpaddr_parse(const char *rsp, char *out, size_t size)
{
    if (rsp == NULL || out == NULL || size == 0) {
        return false;
    }
    const char *p = strstr(rsp, "+CGPADDR:");
    if (p == NULL) {
        return false;
    }
    p = strchr(p, ',');
    if (p == NULL) {
        return false;
    }
    ++p;
    while (*p == ' ' || *p == '"') {
        ++p;
    }
    size_t n = 0;
    while (*p && *p != '"' && *p != ' ' && *p != '\r' && *p != '\n' && n < size - 1) {
        out[n++] = *p++;
    }
    out[n] = '\0';
    return n > 0 && strcmp(out, "0.0.0.0") != 0;
}

/* 激活 PDP：OneMO ML353 使用标准 3GPP 指令（AT+CGACT=1,1），不支持 MIPCALL 系列 */
esp_err_t ml353_pdp_activate(uint32_t timeout_ms)
{
    if (!s_inited || xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(timeout_ms + 5000)) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    char rsp[256];
    esp_err_t ret = ESP_OK;
    int state = -1;

    /* 1. 查询 PDP 是否已激活 */
    ret = at_exec_locked("AT+CGACT?", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS);
    if (ret == ESP_OK) {
        state = cgact_state_of(rsp, 1);
        s_info.mipcall = (state == 1) ? 1 : 0;
        if (state < 0) {
            ESP_LOGW(TAG, "AT+CGACT? no cid=1 line: %s", rsp);
        }
    }
    /* 2. 未激活时先配置 APN 再激活 cid=1 */
    if (ret == ESP_OK && state != 1) {
        char cgdcont[64];
        snprintf(cgdcont, sizeof(cgdcont), "AT+CGDCONT=1,\"IP\",\"%s\"", ML353_APN_DEFAULT);
        esp_err_t cgd_ret = at_exec_locked(cgdcont, rsp, sizeof(rsp), NULL, NULL, true, 5000);
        if (cgd_ret != ESP_OK) {
            ESP_LOGW(TAG, "%s failed: %s rsp=\"%s\"", cgdcont, esp_err_to_name(cgd_ret), rsp);
        }
        ret = at_exec_locked("AT+CGACT=1,1", rsp, sizeof(rsp), NULL, NULL, true, timeout_ms);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "AT+CGACT=1,1 failed: %s rsp=\"%s\"", esp_err_to_name(ret), rsp);
        }
    }
    /* 3. 读取分配的 IP（激活后可能延迟就绪，最多 3 次） */
    if (ret == ESP_OK) {
        s_info.ip[0] = '\0';
        for (int i = 0; i < 3; ++i) {
            if (i > 0) {
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
            ret = at_exec_locked("AT+CGPADDR=1", rsp, sizeof(rsp), NULL, NULL, true, 5000);
            if (ret == ESP_OK && cgpaddr_parse(rsp, s_info.ip, sizeof(s_info.ip))) {
                break;
            }
        }
    }
    if (ret == ESP_OK) {
        s_pdp_ready = true;
        s_info.pdp_ready = true;
        s_info.mipcall = 1;
        ESP_LOGI(TAG, "PDP activated: %s", s_info.ip[0] ? s_info.ip : "(no ip)");
    }
    xSemaphoreGiveRecursive(s_lock);
    return ret;
}

bool ml353_pdp_is_ready(void)
{
    return s_pdp_ready;
}

void ml353_pdp_invalidate(void)
{
    s_pdp_ready = false;
    s_info.pdp_ready = false;
    s_info.mipcall = 0;
}

/* ***************************** PPP 数据通道与 lwIP Socket 接口 ***************************** */

/* 等待 socket 可读/可写：want_write=true 等写就绪，false 等读就绪；>0 就绪，0 超时，<0 错误 */
static int sock_wait_event(int fd, bool want_write, uint32_t timeout_ms)
{
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(fd, &fds);
    struct timeval tv;
    tv.tv_sec = (long)(timeout_ms / 1000U);
    tv.tv_usec = (long)((timeout_ms % 1000U) * 1000U);
    if (want_write) {
        return select(fd + 1, NULL, &fds, NULL, &tv);
    }
    return select(fd + 1, &fds, NULL, NULL, &tv);
}

/* RNDIS 数据通道就绪：UART 保持 AT 命令态，发送 USB 网卡拨号（AT+MDIALUP=1,1）并等待 RNDIS 网卡 DHCP 获取 IP。
 * 原生 RNDIS 拨号入口：供 gsm/update/upload 直接调用。 */
esp_err_t ml353_rndis_connect(uint32_t timeout_ms)
{
    if (!s_inited || s_dce == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t init_ret = ml353_rndis_init();
    if (init_ret != ESP_OK) {
        ESP_LOGW(TAG, "ml353_rndis_init failed: %s", esp_err_to_name(init_ret));
        return init_ret;
    }
    if (ml353_rndis_is_up()) {
        return ESP_OK;
    }
    if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(5000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    char rsp[256];
    /* 已拨号（+MDIALUP: 1,1,...）时跳过重复拨号，避免模组对已激活连接返回 +CME ERROR: unknown error */
    rsp[0] = '\0';
    esp_err_t ret = ESP_FAIL;
    if (at_exec_locked("AT+MDIALUP?", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS) == ESP_OK &&
        (strstr(rsp, "+MDIALUP: 1,1,") != NULL || strstr(rsp, "+MDIALUP: 1, 1,") != NULL)) {
        ESP_LOGI(TAG, "RNDIS MDIALUP already connected, skip redial");
        ret = ESP_OK;
    }
    /* ML353A 实测需要三参数：cid(1), connect(1), conn_interface(0=USB)；两参数返回 unknown error */
    if (ret != ESP_OK) {
        rsp[0] = '\0';
        ret = at_exec_locked("AT+MDIALUP=1,1,0", rsp, sizeof(rsp), NULL, NULL, true, 8000);
    }
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "AT+MDIALUP=1,1,0 failed (%s, rsp=\"%s\"), try 2-arg MDIALUP", esp_err_to_name(ret), rsp);
        rsp[0] = '\0';
        ret = at_exec_locked("AT+MDIALUP=1,1", rsp, sizeof(rsp), NULL, NULL, true, 8000);
    }
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "AT+MDIALUP 2-arg failed (%s, rsp=\"%s\"), try MIPCALL=1,1", esp_err_to_name(ret), rsp);
        rsp[0] = '\0';
        ret = at_exec_locked("AT+MIPCALL=1,1", rsp, sizeof(rsp), NULL, NULL, true, 8000);
    }
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "RNDIS dial OK");
        if (!s_pdp_ready) {
            (void)ml353_pdp_activate(10000);    /* 内部查 AT+CGACT?，已激活则只读回 IP 缓存 */
        }
    } else {
        ESP_LOGW(TAG, "RNDIS dial cmds failed (last %s, rsp=\"%s\"), fallback PDP activate (CGACT)",
                 esp_err_to_name(ret), rsp);
        ml353_pdp_invalidate();
        (void)ml353_pdp_activate(10000);
    }
    /* 诊断查询 USB 拨号状态（模组不支持时只记录 trace，不阻断后续等 IP） */
    rsp[0] = '\0';
    if (at_exec_locked("AT+MDIALUP?", rsp, sizeof(rsp), NULL, NULL, true, ML353_AT_TIMEOUT_MS) == ESP_OK &&
        strstr(rsp, "+MDIALUP:") != NULL) {
        ESP_LOGI(TAG, "MDIALUP status: %s", rsp);
    }
    xSemaphoreGiveRecursive(s_lock);

    /* 拨号已发起/建立，立即重启网卡 DHCP 客户端发起 Discover（避开 lwIP DHCP 退避或 LOST_IP 等待） */
    (void)ml353_rndis_kick_dhcp();

    if (ml353_rndis_wait_ip(timeout_ms) != ESP_OK) {
        ESP_LOGW(TAG, "RNDIS wait IP timeout (%lu ms)", (unsigned long)timeout_ms);
        return ESP_ERR_TIMEOUT;
    }
    ESP_LOGI(TAG, "RNDIS online, netif IP=%s if=%s", ml353_rndis_get_ip(), ml353_rndis_get_ifname());
    return ESP_OK;
}

esp_err_t ml353_tcp_close_all(void)
{
    if (!s_inited || s_dce == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(5000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    /* RNDIS 模式下 UART 始终处于 AT 命令态：仅关闭本地 link socket，不发 +++、不断开 USB 拨号 */
    for (int i = 0; i < ML353_TCP_LINK_MAX; ++i) {
        link_close_locked(i);
    }
    xSemaphoreGiveRecursive(s_lock);
    return ESP_OK;
}

esp_err_t ml353_tcp_open(uint8_t link, const char *host, uint16_t port, uint32_t timeout_ms)
{
    if (link >= ML353_TCP_LINK_MAX || host == NULL || host[0] == '\0' || port == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }

    /* RNDIS 未获取 IP 时先发起 USB 拨号并等 RNDIS DHCP IP（模组无 MIPOPEN，TCP 走 USB RNDIS 虚拟网卡） */
    uint32_t rndis_timeout = (timeout_ms > ML353_RNDIS_WAIT_MS) ? timeout_ms : ML353_RNDIS_WAIT_MS;
    esp_err_t rndis_ret = ml353_rndis_connect(rndis_timeout);
    if (rndis_ret != ESP_OK) {
        ESP_LOGW(TAG, "TCP link %u open: RNDIS not ready (%s)", (unsigned)link, esp_err_to_name(rndis_ret));
        return rndis_ret;
    }

    /* 先关闭同名旧链路（短暂持锁） */
    if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(2000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    link_close_locked(link);
    xSemaphoreGiveRecursive(s_lock);

    /* 域名解析与 TCP 三次握手期间不持 s_lock：避免连接等待（最长 timeout_ms）阻塞其他链路 socket 收发 */
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
    int gai = getaddrinfo(host, port_str, &hints, &res);
    if (gai != 0 || res == NULL) {
        ESP_LOGW(TAG, "TCP link %u open: resolve %s failed (%d)", (unsigned)link, host, gai);
        return ESP_FAIL;
    }

    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        freeaddrinfo(res);
        ESP_LOGW(TAG, "TCP link %u open: socket() failed (errno=%d)", (unsigned)link, errno);
        return ESP_FAIL;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }

    /* 4G 业务必须走 RNDIS 网卡：板载以太网同时在线时 lwIP 新建连接可能选到默认网卡 eth，
     * 这里用 SO_BINDTODEVICE 显式绑定到 USB RNDIS 的 lwIP 网卡名（形如 "en2"） */
    const char *rndis_ifname = ml353_rndis_get_ifname();
    if (rndis_ifname != NULL && rndis_ifname[0] != '\0') {
        struct ifreq ifr;
        memset(&ifr, 0, sizeof(ifr));
        strncpy(ifr.ifr_name, rndis_ifname, sizeof(ifr.ifr_name) - 1);
        if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &ifr, sizeof(ifr)) != 0) {
            ESP_LOGW(TAG, "TCP link %u bind to RNDIS netif %s failed (errno=%d)", (unsigned)link, rndis_ifname, errno);
        } else {
            ESP_LOGI(TAG, "TCP link %u socket bound to RNDIS netif %s", (unsigned)link, rndis_ifname);
        }
    } else {
        ESP_LOGW(TAG, "TCP link %u get RNDIS netif name failed, use default route", (unsigned)link);
    }

    esp_err_t ret = ESP_OK;
    int rc = connect(fd, res->ai_addr, res->ai_addrlen);
    freeaddrinfo(res);
    if (rc != 0) {
        if (errno != EINPROGRESS) {
            ESP_LOGW(TAG, "TCP link %u open %s:%u failed immediately (errno=%d)", (unsigned)link, host, (unsigned)port, errno);
            ret = ESP_FAIL;
        } else {
            int w = sock_wait_event(fd, true, timeout_ms);
            if (w > 0) {
                int so_err = 0;
                socklen_t so_len = sizeof(so_err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
                    ESP_LOGW(TAG, "TCP link %u open %s:%u failed (so_error=%d)", (unsigned)link, host, (unsigned)port, so_err);
                    ret = ESP_FAIL;
                }
            } else if (w == 0) {
                ESP_LOGW(TAG, "TCP link %u open %s:%u timeout (%lu ms)", (unsigned)link, host, (unsigned)port, (unsigned long)timeout_ms);
                ret = ESP_ERR_TIMEOUT;
            } else {
                ESP_LOGW(TAG, "TCP link %u open %s:%u select failed (errno=%d)", (unsigned)link, host, (unsigned)port, errno);
                ret = ESP_FAIL;
            }
        }
    }
    if (ret == ESP_OK) {
        if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(2000)) != pdTRUE) {
            (void)close(fd);
            return ESP_ERR_TIMEOUT;
        }
        link_close_locked(link);
        s_links[link].fd = fd;
        s_links[link].open = true;
        s_links[link].disconn = false;
        xSemaphoreGiveRecursive(s_lock);
        ESP_LOGI(TAG, "TCP link %u connected to %s:%u", (unsigned)link, host, (unsigned)port);
    } else {
        (void)close(fd);
    }
    return ret;
}

esp_err_t ml353_tcp_send(uint8_t link, const uint8_t *data, size_t len)
{
    if (link >= ML353_TCP_LINK_MAX || (!data && len > 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len == 0) {
        return ESP_OK;
    }
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(5000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    int fd = s_links[link].fd;
    if (!s_links[link].open || s_links[link].disconn || fd < 0) {
        xSemaphoreGiveRecursive(s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = ESP_OK;
    size_t off = 0;
    while (off < len) {
        int n = send(fd, data + off, len - off, 0);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            if (sock_wait_event(fd, true, ML353_SOCK_SEND_TIMEOUT_MS) <= 0) {
                ESP_LOGW(TAG, "TCP link %u send timeout at %u/%u", (unsigned)link, (unsigned)off, (unsigned)len);
                ret = ESP_ERR_TIMEOUT;
                break;
            }
            continue;
        }
        ESP_LOGW(TAG, "TCP link %u send failed at %u/%u (errno=%d)", (unsigned)link, (unsigned)off, (unsigned)len, errno);
        ret = ESP_FAIL;
        break;
    }
    if (ret != ESP_OK) {
        link_break_locked(link);
    }
    xSemaphoreGiveRecursive(s_lock);
    return ret;
}

int ml353_tcp_close(uint8_t link)
{
    if (link >= ML353_TCP_LINK_MAX || !s_inited) {
        return -1;
    }
    if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(3000)) != pdTRUE) {
        return -1;
    }
    link_close_locked(link);
    xSemaphoreGiveRecursive(s_lock);
    return 0;
}

int ml353_tcp_read(uint8_t link, uint8_t *buf, size_t max_len, uint32_t timeout_ms)
{
    if (link >= ML353_TCP_LINK_MAX || buf == NULL || max_len == 0) {
        return -1;
    }
    if (!s_inited) {
        return 0;
    }
    if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(timeout_ms + 200U)) != pdTRUE) {
        return 0;
    }
    int ret = 0;
    int fd = s_links[link].fd;
    if (!s_links[link].open || s_links[link].disconn || fd < 0) {
        xSemaphoreGiveRecursive(s_lock);
        return 0;
    }
    if (!ml353_rndis_is_up()) {
        /* RNDIS 已掉线（丢 IP）：标记断链让上层 ml353_tcp_is_disconnected 感知并重建 */
        link_break_locked(link);
        xSemaphoreGiveRecursive(s_lock);
        return 0;
    }
    if (sock_wait_event(fd, false, timeout_ms) > 0) {
        int n = recv(fd, buf, max_len, 0);
        if (n > 0) {
            ret = n;
        } else if (n == 0) {
            ESP_LOGW(TAG, "TCP link %u closed by peer", (unsigned)link);
            link_break_locked(link);
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            ESP_LOGW(TAG, "TCP link %u recv failed (errno=%d)", (unsigned)link, errno);
            link_break_locked(link);
        }
    }
    xSemaphoreGiveRecursive(s_lock);
    return ret;
}

int ml353_tcp_is_disconnected(uint8_t link)
{
    if (link >= ML353_TCP_LINK_MAX) {
        return 1;
    }
    if (s_links[link].open && !s_links[link].disconn && ml353_rndis_is_up()) {
        return 0;
    }
    return 1;
}

uint32_t ml353_get_generation(void)
{
    return s_generation;
}

void ml353_set_at_trace_cb(ml353_at_trace_cb_t cb)
{
    s_trace_cb = cb;
}

void ml353_get_info(ml353_info_t *info)
{
    if (info == NULL) {
        return;
    }
    if (s_inited && xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(20)) == pdTRUE) {
        *info = s_info;
        xSemaphoreGiveRecursive(s_lock);
    } else {
        *info = s_info;
    }
    /* Web 流程页展示的 ip 优先显示当前实际数据面 RNDIS 网卡 IP */
    if (ml353_rndis_is_up()) {
        snprintf(info->ip, sizeof(info->ip), "%s", ml353_rndis_get_ip());
    }
    info->at_seq = s_at_seq;
}

/* ***************************** 自检任务 ***************************** */

static void ml353_test_task(void *arg)
{
    (void)arg;
    esp_err_t ret = ml353_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "AT startup failed: %s (check power, TX/RX and baud rate)", esp_err_to_name(ret));
        vTaskDelete(NULL);
        return;
    }

    char rsp[128];
    ESP_LOGI(TAG, "AT ready");
    if (at_exec_locked("AT+CGMM", rsp, sizeof(rsp), NULL, NULL, true, 2000) == ESP_OK) {
        ESP_LOGI(TAG, "Model: %s", rsp);
    }
    for (int i = 0; i < 15; ++i) {
        bool ready;
        char cpin[64];
        int rssi, ber, stat;
        ret = ml353_sim_ready(&ready, cpin, sizeof(cpin));
        if (ret != ESP_OK || !ready) {
            ESP_LOGW(TAG, "SIM not ready, CPIN response: \"%s\" (%s)", cpin,
                     ret == ESP_OK ? "not READY" : esp_err_to_name(ret));
        } else {
            if (ml353_get_signal(&rssi, &ber) == ESP_OK) {
                ESP_LOGI(TAG, "SIM ready, CSQ: %d,%d", rssi, ber);
            }
            ret = ml353_get_registration(&stat);
            if (ret == ESP_OK) {
                ESP_LOGI(TAG, "CEREG status: %d", stat);
                if (stat == 1 || stat == 5) {
                    ESP_LOGI(TAG, "LTE registered (%s)", stat == 1 ? "home" : "roaming");
                    vTaskDelete(NULL);
                    return;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    ESP_LOGW(TAG, "LTE registration not confirmed");
    vTaskDelete(NULL);
}

esp_err_t ml353_test(void)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    return xTaskCreate(ml353_test_task, "ml353_test", 4096, NULL, 4, NULL) == pdPASS
           ? ESP_OK : ESP_ERR_NO_MEM;
}
/******************************************  (END OF FILE) **********************************************/
