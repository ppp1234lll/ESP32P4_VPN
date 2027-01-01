/*
*********************************************************************************************************
*    模块名称: ML353 4G 模组 AT 与 USB RNDIS 驱动（esp_modem AT + iot_usbh_rndis 官方组件）
*    功能说明: UART4，115200 8N1 常驻 AT 命令模式，DTE/DCE 由 esp_modem 创建，AT 指令走 esp_modem_command。
*              平台/OTA/上传 TCP 业务走 USB RNDIS 网卡（ESP32-P4 USB-OTG1 内部 FS PHY，DM=GPIO26/DP=GPIO27），
*              模组侧自动配置 MDIALUPCFG mode=0（回退 QCFG usbnet=3）+ AT+MDIALUP=1,1 拨号，模组 RNDIS
*              接口经 ml353_rndis.c 挂接为 esp_netif（DHCP Client），业务经 lwIP socket 并绑定该网卡收发。
*              原理图 TXD、RXD 以模组为参照，MCU 侧收发方向相反。
*              Q6、Q10 反相，MCU 输出高电平时分别拉低模组 PWRKEY、RESET_N。
*              双卡单待：外置卡 SIM1 接模组 USIM0（卡槽 0），贴片卡 SIM2 接模组 USIM1（卡槽 1），
*              由 AT*SELECTSIMSLOT 选卡（AT+SINGLESIM 等价）；模组重启默认 CFUN=5，需主动设 CFUN=1。
*    修改记录 :
*        V1.0    2026-12-21   --       建立 ML353 驱动头文件（基础 AT 与状态查询接口）
*        V1.5    2026-12-26   --       配套原生 UART4 驱动：声明 PDP 激活/去激活、MIP 链路开闭/收发、BSD 风格 socket 接口与 generation 接口
*        V2.0    2026-12-28   --       改用 espressif/esp_modem 官方组件：新增 AT 流程追踪回调与模组信息快照接口，
*                                      保持原有 ml353_* 业务接口签名不变
*        V2.1    2026-12-28   --       双卡自动选择：先短窗口探测 SIM1（外置插卡/USIM0），不存在则回退
*                                      SIM2（贴片卡/USIM1）；新增 ml353_auto_select_sim/ml353_get_sim_slot
*        V2.2    2026-12-28   --       选卡存在性统一用 AT+CPIN? 判定；SIM1 不存在只切一次 SIM2 并驻留，
*                                      后续重试只查 CPIN，绝不因 SIM 不存在反复切换卡槽
*        V2.3    2026-12-28   --       PDP 激活改用 OneMO 支持的标准指令 AT+CGACT*（原 MIPCALL 非本模组指令）
*        V2.4    2026-12-28   --       明确 ml353_get_signal 的 rssi/ber 可只取其一（另一传 NULL），与实现一致
*        V2.5    2026-12-29   --       改走 PPP 方案：新增 ml353_rndis_connect/stop/is_data_mode/is_up/get_ip，
*                                      ml353_tcp_open/send/read/close 改为 lwIP socket 语义（签名不变）
*        V2.6    2026-12-29   --       明确 PPP 数据态下 AT 类接口语义：ml353_get_registration 返回缓存 CEREG，
*                                      ml353_get_signal 返回 ESP_ERR_INVALID_STATE（UART 被 PPP 帧占用）
*        V2.7    2026-12-30   --       数据面改为 USB RNDIS（UART 常驻 AT 命令态，不再切 PPP 数据模式）：
*                                      ml353_get_signal/get_registration 在线可直接 AT 查询；
*                                      ml353_ppp_* 系列接口作为兼容封装映射到 RNDIS 网卡状态与网卡名
*        V2.8    2026-12-31   --       移除兼容接口名：删除 ml353_ppp_*（stop/is_data_mode/is_up/get_ip/get_ifname）与旧
*                                      ML353_SIM_SLOT 宏；ml353_mip_* 更名 ml353_tcp_*，ML353_MIP_* 更名 ML353_TCP_LINK_*
*        V2.9    2027-01-01   --       新增 ml353_set_sim_pref/ml353_get_sim_pref（Web 手动首选卡槽：-1=自动，
*                                      0=SIM1 外置插卡，1=SIM2 贴片卡）；冷启动/复位选卡时优先按首选卡槽切换并驻留
*********************************************************************************************************
*/
#ifndef DRIVERS_ML353_H
#define DRIVERS_ML353_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_err.h"

#define ML353_UART_NUM           UART_NUM_4     // UART2 由控制板占用
#define ML353_BAUD_RATE          115200
#define ML353_TX_GPIO            GPIO_NUM_10    // MCU TX -> 4G-RXD
#define ML353_RX_GPIO            GPIO_NUM_11    // MCU RX <- 4G-TXD
#define ML353_CTRL_GPIO          GPIO_NUM_7
#define ML353_CTRL_ON_LEVEL      1              // 4G_CTRL 高电平开启供电
#define ML353_POWER_STABLE_MS    200            // 等待 VBAT 稳定
#define ML353_RESET_GPIO         GPIO_NUM_8
#define ML353_PWRKEY_GPIO        GPIO_NUM_9

/* 参考 ML307 系列硬件兼容性手册，具体脉宽以所用 ML353 版本为准。 */
#define ML353_PWRKEY_MS          2500
#define ML353_RESET_MS           400
#define ML353_AT_TIMEOUT_MS      2000
#define ML353_SIM_SLOT_SIM1      0                  // SIM1 外置插卡（模组 USIM0），优先探测
#define ML353_SIM_SLOT_SIM2      1                  // SIM2 贴片卡（模组 USIM1），SIM1 不存在时使用
#define ML353_APN_DEFAULT        "CMIOT"            // 移动物联卡 APN，与参考工程一致

/* 在应用启动时初始化一次，开机和复位期间串行化所有 AT 请求。 */
esp_err_t ml353_init(void);
esp_err_t ml353_start(void);                     // 先探测 AT，无应答才触发一次开机
esp_err_t ml353_reset(void);                     // 硬件复位并等待 AT 就绪

/* 单条文本指令最多 256 字节，不含回车换行。响应去除回显、空行和末尾 OK，可用 NULL, 0 忽略。
 * 多行响应以换行符分隔，缓冲区不足返回 ESP_ERR_INVALID_SIZE。同步命令期间可能混入主动上报。
 * 例如 ml353_at("AT+CGMM", buf, sizeof(buf), 2000)，不用于透传和等待 > 提示符的命令。 */
esp_err_t ml353_at(const char *cmd, char *response, size_t size, uint32_t timeout_ms);
esp_err_t ml353_select_sim(int slot);               // 手动切换卡槽（0=SIM1/USIM0，1=SIM2/USIM1）并驻留该槽
int ml353_auto_select_sim(void);                    // AT+CPIN? 查 SIM1，不存在则切一次 SIM2 驻留；返回驻留卡槽号，失败 -1
int ml353_get_sim_slot(void);                       // 查询当前实际使用的卡槽号（0=SIM1 插卡，1=SIM2 贴片卡，-1=未选）
void ml353_set_sim_pref(int slot);                  // 设置首选卡槽（-1=自动：SIM1 优先回退 SIM2，0=SIM1 插卡，1=SIM2 贴片卡）
int ml353_get_sim_pref(void);                       // 查询首选卡槽（-1=自动，0=SIM1，1=SIM2）
esp_err_t ml353_sim_ready(bool *ready, char *out, size_t size); // AT+CPIN?；out 可为 NULL,0，否则复制应答原文
esp_err_t ml353_get_signal(int *rssi, int *ber); // AT+CSQ，99 表示未知；rssi/ber 可只取其一；UART 常驻 AT 态随时可查
esp_err_t ml353_get_registration(int *stat);     // AT+CEREG?，1 本地注册，5 漫游注册；UART 常驻 AT 态直接实时查询
esp_err_t ml353_test(void);                      // 启动一次性自检任务

/*
 * TCP Socket 数据通道（USB RNDIS 网卡 + lwIP socket）
 * link 分配约定：0=4G 平台 TCP，1=4G OTA HTTP，2=隧道服务器长连接，3=4G 日志上传 HTTP
 * 注：UART4 始终为 AT 命令通道；RNDIS USB 接口承载 IP 数据，socket 创建后绑定 RNDIS 网卡
 */
#define ML353_TCP_LINK_PLATFORM      0
#define ML353_TCP_LINK_OTA           1
#define ML353_TCP_LINK_TUNNEL        2
#define ML353_TCP_LINK_UPLOAD        3
#define ML353_TCP_LINK_MAX           4

/* 激活 PDP（AT+CGACT? 查状态，未激活时先 CGDCONT 配 APN 再 CGACT=1,1），成功后缓存 PDP 状态 */
esp_err_t ml353_pdp_activate(uint32_t timeout_ms);
bool ml353_pdp_is_ready(void);
void ml353_pdp_invalidate(void);                    /* 链路异常或模组重启后清除 PDP 缓存标志 */

/* -------- USB RNDIS 数据通道 -------- */
/* 发起 USB RNDIS 拨号（AT+MDIALUP=1,1，必要时兜底 PDP 激活）并等待 RNDIS 网卡获取 IP；失败/超时返回非 ESP_OK */
esp_err_t ml353_rndis_connect(uint32_t timeout_ms);
/* 关闭全部 TCP link socket（UART 常驻 AT 命令态，不发 +++、不断开模组 USB 拨号） */
esp_err_t ml353_tcp_close_all(void);

/* TCP 打开：确保 RNDIS 在线后以 lwIP socket 非阻塞 connect 到 host:port（绑定 RNDIS 网卡，支持域名/IPv4） */
esp_err_t ml353_tcp_open(uint8_t link, const char *host, uint16_t port, uint32_t timeout_ms);
/* TCP 发送：内部循环 send 直至整包发出，失败/超时置 link 断链并返回非 ESP_OK */
esp_err_t ml353_tcp_send(uint8_t link, const uint8_t *data, size_t len);
/* TCP 关闭：close 对应 socket 并清除打开/断链标记 */
int ml353_tcp_close(uint8_t link);
/* 读取指定 link 的已到达数据，超时无数据返回 0，参数错误返回 -1 */
int ml353_tcp_read(uint8_t link, uint8_t *buf, size_t max_len, uint32_t timeout_ms);
/* 对端已断开、发送失败、PPP 掉线或已关闭时返回 1 */
int ml353_tcp_is_disconnected(uint8_t link);
/* 模组重启代数（收到 +MATREADY 或执行硬件复位时递增），供上层链路发现模组重启并重初始化 */
uint32_t ml353_get_generation(void);

/* ------------------------- AT 流程追踪（供 Web 界面展示每个流程） ------------------------- */
typedef enum
{
    ML353_TRACE_OK = 0,
    ML353_TRACE_FAIL,
    ML353_TRACE_TIMEOUT
} ml353_trace_result_t;

typedef void (*ml353_at_trace_cb_t)(uint32_t seq, const char *cmd, const char *rsp,
                                    ml353_trace_result_t result, uint32_t time_ms);

typedef struct
{
    char model[40];         // AT+CGMM
    char firmware[40];      // AT+CGMR
    char ccid[24];          // AT*ICCID?
    char imei[20];          // AT+CGSN
    char ip[20];            // AT+CGPADDR=1
    char cclk[32];          // AT+CCLK?
    int sim_slot;           // 当前卡槽 0/1
    int csq;                // AT+CSQ RSSI，99 未知
    int ber;                // AT+CSQ BER，99 未知
    int cereg;              // AT+CEREG? stat
    int mipcall;            // AT+CGACT? cid=1 状态，1 已激活
    bool pdp_ready;         // PDP 缓存状态
    uint32_t generation;    // +MATREADY/硬件复位代数
    uint32_t reset_count;   // 软件触发硬件复位次数
    uint32_t urc_count;     // 已处理 +MIPURC/+MATREADY 数
    uint32_t at_seq;        // 已执行 AT 命令序号
} ml353_info_t;

/* 注册 AT 指令追踪回调（由业务层 gsm_flow_init 注册，驱动不反向依赖 tasks 组件） */
void ml353_set_at_trace_cb(ml353_at_trace_cb_t cb);
/* 读取驱动缓存的模组信息快照（不触发任何 AT 通信，可在 httpd 线程安全调用） */
void ml353_get_info(ml353_info_t *info);

#endif
/******************************************  (END OF FILE) **********************************************/
