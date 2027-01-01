/*
*********************************************************************************************************
*    模块名称: ML353 4G 模组 USB RNDIS 网卡驱动（espressif/iot_usbh_rndis 官方组件版）
*    功能说明: 使用官方 iot_usbh_rndis 0.5.3 + iot_usbh_cdc 3.1.1 + iot_eth 1.1.0 实现 USB RNDIS 主机协议，
*              通过 iot_eth_netif_glue 挂接为标准 esp_netif（DHCP Client），向业务层提供 RNDIS IP 与网卡名。
*              硬件通道：USB-OTG1 全速控制器（内部 FS PHY，DM=GPIO26、DP=GPIO27）。
*              共存说明：USB Host 库全局单例，由 board_usb_host_init() 统一以 peripheral_map=BIT0|BIT1
*                        安装（OTG0 给 UVC，OTG1 给 4G RNDIS），并只运行一个 usb_host_lib_handle_events
*                        任务；因此 iot_usbh_cdc 安装时必须 skip_init_usb_host_driver=true。
*              设备匹配：match_id_list 放开 VID/PID，再由官方 usbh_rndis_interface_check 严格匹配
*                        RNDIS IAD（0xE0/0x01/0x03 或 0xEF/0x04/0x01），非 RNDIS 设备不会占用接口。
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-30   --       新建文件：实现 RNDIS 驱动安装、esp_netif 绑定与 IP 事件跟踪
*        V1.1    2026-12-30   --       实板联调：新增 ml353_rndis_kick_dhcp()（模组拨号成功后重启 DHCP 立即
*                                      发起 Discover）及 TX/RX/DHCP/ARP 帧计数统计，定位 DHCP 不通根因
*        V1.2    2026-12-30   --       修复官方 iot_usbh_rndis 0.5.3 主机 MAC 取错 OID 的问题：组件误用
*                                      OID_802_3_CURRENT_ADDRESS（模组自身 MAC AC:21:6C:D3:E7:43）作为
*                                      上位机网卡 MAC，导致与模组 RNDIS 口 MAC 冲突、组播环回、DHCP 不应答；
*                                      按 Linux rndis_host.c 改用 OID_802_3_PERMANENT_ADDRESS 作为主机 MAC，
*                                      在 DHCP 启动前重新设置到 esp_netif（不改 managed_components）
*        V1.3    2026-12-30   --       实板调通：配合 CONFIG_RNDIS_DISABLE_CDC_NOTIFICATION=y（纯主机轮询避免
*                                      EP0 控制通道卡死）与模组 MDIALUPCFG workmode=1（网卡模式），RNDIS DHCP
*                                      成功获取蜂窝侧 IP/DNS 并连上平台 TCP；清理临时诊断代码与 hex 打印
*        V1.4    2026-12-31   --       统计官方 RNDIS 驱动发送耗时、字节数和失败次数，供隧道测速
*        V1.5    2027-01-01   --       新增 ml353_rndis_reset_lease()：切换 SIM 卡后停止 DHCP 并清除缓存 IP，
*                                      使下次 ml353_rndis_connect() 重新拨号并获取新卡 IP
*********************************************************************************************************
*/
#include "ml353_rndis.h"
#include "uvc.h"                    /* board_usb_host_init：双端口共享 USB Host 安装与唯一事件循环 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_event.h"
#include "esp_timer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "usb/usb_host.h"
#include "iot_usbh_cdc.h"
#include "iot_usbh_rndis.h"
#include "iot_eth.h"
#include "iot_eth_netif_glue.h"

static const char *TAG = "ml353_rndis";

/* VID/PID 放开由 RNDIS IAD 描述符二次确认；静态常量存储，生命周期覆盖整个驱动 */
static const usb_device_match_id_t s_rndis_match_id[] = {
    {
        .match_flags = USB_DEVICE_ID_MATCH_VID_PID,
        .idVendor = USB_DEVICE_VENDOR_ANY,
        .idProduct = USB_DEVICE_PRODUCT_ANY,
    },
    { .match_flags = 0 }
};

static iot_eth_driver_t *s_rndis_driver = NULL;
static iot_eth_handle_t s_rndis_eth = NULL;
static iot_eth_netif_glue_handle_t s_rndis_glue = NULL;
static esp_netif_t *s_rndis_netif = NULL;

static volatile bool s_init_done = false;
static volatile bool s_cdc_installed = false;
static volatile bool s_evt_registered = false;
static volatile bool s_link_up = false;
static volatile bool s_ip_up = false;
static char s_rndis_ip[20] = {0};
static uint8_t s_rndis_mac[6] = {0};
static bool s_mac_valid = false;
static portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;

/* 获取单调毫秒时钟 */
static uint32_t rndis_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

/* ---------------- 网卡收发帧统计（包装驱动 transmit 与 netif 输入路径，不修改第三方组件） ---------------- */
static volatile uint32_t s_tx_pkts = 0;      /* 送入 RNDIS 驱动发送的总帧数 */
static volatile uint32_t s_rx_pkts = 0;      /* 从 RNDIS 驱动收到的总帧数 */
static volatile uint32_t s_tx_dhcp = 0;      /* 发出的 DHCP Discover/Request 帧数 */
static volatile uint32_t s_rx_dhcp = 0;      /* 收到的 DHCP Offer/Ack 帧数 */
static volatile uint32_t s_tx_arp = 0;       /* 发出的 ARP 帧数 */
static volatile uint32_t s_rx_arp = 0;       /* 收到的 ARP 帧数 */
static volatile uint32_t s_tx_ok = 0;        /* 底层驱动返回 ESP_OK 的发送帧数 */

typedef esp_err_t (*rndis_raw_tx_fn_t)(iot_eth_driver_t *driver, uint8_t *data, size_t len);
static rndis_raw_tx_fn_t s_orig_driver_tx = NULL;

/* RNDIS OID 与消息常量（对齐 RNDIS 规范与官方 priv_include/usbh_rndis_protocol.h） */
#define ML353_RNDIS_QUERY_MSG_TYPE       0x00000004u
#define ML353_RNDIS_QUERY_CMPLT_TYPE     0x80000004u
#define ML353_OID_802_3_CURRENT_ADDRESS  0x01010102u
#define ML353_OID_802_3_PERM_ADDRESS     0x01010101u
#define ML353_RNDIS_QUERY_REQ_ID         0x5A000001u

static uint8_t s_host_mac[6] = {0};
static bool s_host_mac_valid = false;

static uint32_t rndis_rd_u32(const uint8_t *p)
{
    return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void rndis_wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

/* 通过公开 CDC 自定义请求在 EP0 上直接查询一个 RNDIS OID（与官方组件请求格式一致，接口号 0） */
static esp_err_t rndis_raw_query_oid(uint32_t oid, uint8_t *info_out, uint32_t info_max, uint32_t *info_len)
{
    if (s_rndis_driver == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    usbh_cdc_port_handle_t port = usb_rndis_get_cdc_port_handle(s_rndis_driver);
    if (port == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t cmd[28] = {0};
    rndis_wr_u32(cmd + 0, ML353_RNDIS_QUERY_MSG_TYPE);
    rndis_wr_u32(cmd + 4, sizeof(cmd));
    rndis_wr_u32(cmd + 8, ML353_RNDIS_QUERY_REQ_ID);
    rndis_wr_u32(cmd + 12, oid);
    rndis_wr_u32(cmd + 16, 0);      /* InformationBufferLength */
    rndis_wr_u32(cmd + 20, 20);     /* InformationBufferOffset（相对 RequestId 字段） */
    rndis_wr_u32(cmd + 24, 0);      /* DeviceVcHandle */

    esp_err_t ret = usbh_cdc_send_custom_request(port, 0x21, CDC_REQ_SEND_ENCAPSULATED_COMMAND, 0, 0, sizeof(cmd), cmd);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "RNDIS raw query oid=0x%08lx send failed: %s", (unsigned long)oid, esp_err_to_name(ret));
        return ret;
    }

    static uint8_t s_resp[256];
    memset(s_resp, 0, sizeof(s_resp));
    ret = usbh_cdc_send_custom_request(port, 0xA1, CDC_REQ_GET_ENCAPSULATED_RESPONSE, 0, 0, sizeof(s_resp), s_resp);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "RNDIS raw query oid=0x%08lx resp failed: %s", (unsigned long)oid, esp_err_to_name(ret));
        return ret;
    }

    uint32_t mtype = rndis_rd_u32(s_resp + 0);
    uint32_t status = rndis_rd_u32(s_resp + 12);
    uint32_t rlen = rndis_rd_u32(s_resp + 16);
    uint32_t roff = rndis_rd_u32(s_resp + 20);
    uint32_t data_off = 8u + roff;   /* 官方 RNDIS_RESPONSE_DATA_OFFSET_BASE(8) + InformationBufferOffset */
    if (mtype != ML353_RNDIS_QUERY_CMPLT_TYPE || status != 0 || rlen > info_max || data_off + rlen > sizeof(s_resp)) {
        ESP_LOGW(TAG, "RNDIS raw query oid=0x%08lx bad resp: type=0x%08lx status=0x%08lx len=%lu off=%lu",
                 (unsigned long)oid, (unsigned long)mtype, (unsigned long)status, (unsigned long)rlen, (unsigned long)roff);
        return ESP_ERR_INVALID_RESPONSE;
    }
    memcpy(info_out, s_resp + data_off, rlen);
    if (info_len != NULL) {
        *info_len = rlen;
    }
    return ESP_OK;
}

/* 按 Linux rndis_host.c 方式获取上位机 MAC：优先 OID_802_3_PERMANENT_ADDRESS，失败则用本地唯一 MAC 兜底 */
static bool rndis_get_host_mac(uint8_t mac_out[6])
{
    if (s_host_mac_valid) {
        memcpy(mac_out, s_host_mac, 6);
        return true;
    }
    uint8_t cur_mac[6] = {0};
    uint32_t len = 0;
    if (rndis_raw_query_oid(ML353_OID_802_3_CURRENT_ADDRESS, cur_mac, sizeof(cur_mac), &len) == ESP_OK && len >= 6) {
        ESP_LOGI(TAG, "RNDIS OID CURRENT_ADDRESS=%02X:%02X:%02X:%02X:%02X:%02X",
                 cur_mac[0], cur_mac[1], cur_mac[2], cur_mac[3], cur_mac[4], cur_mac[5]);
    }

    uint8_t perm_mac[6] = {0};
    len = 0;
    if (rndis_raw_query_oid(ML353_OID_802_3_PERM_ADDRESS, perm_mac, sizeof(perm_mac), &len) == ESP_OK && len >= 6) {
        ESP_LOGI(TAG, "RNDIS OID PERMANENT_ADDRESS=%02X:%02X:%02X:%02X:%02X:%02X",
                 perm_mac[0], perm_mac[1], perm_mac[2], perm_mac[3], perm_mac[4], perm_mac[5]);
        bool nonzero = false;
        for (int i = 0; i < 6; ++i) {
            if (perm_mac[i] != 0) {
                nonzero = true;
            }
        }
        if (nonzero && !(perm_mac[0] & 0x01)) {
            memcpy(s_host_mac, perm_mac, 6);
            s_host_mac_valid = true;
            memcpy(mac_out, s_host_mac, 6);
            return true;
        }
    }

    /* 兜底：ESP32 eFuse ETH MAC 翻转第 5 字节生成与模组口 MAC 不同的本机地址 */
    if (esp_read_mac(s_host_mac, ESP_MAC_ETH) == ESP_OK) {
        s_host_mac[5] ^= 0x55;
        s_host_mac[0] = (uint8_t)((s_host_mac[0] & ~0x01) | 0x02);
        s_host_mac_valid = true;
        ESP_LOGW(TAG, "Fallback to local host MAC %02X:%02X:%02X:%02X:%02X:%02X",
                 s_host_mac[0], s_host_mac[1], s_host_mac[2], s_host_mac[3], s_host_mac[4], s_host_mac[5]);
        memcpy(mac_out, s_host_mac, 6);
        return true;
    }
    return false;
}

/* 判断以太网帧是否为 DHCP（IPv4/UDP，源或目的端口为 67/68） */
static bool rndis_eth_is_dhcp(const uint8_t *data, size_t len)
{
    if (data == NULL || len < 42) {
        return false;
    }
    uint16_t ethertype = ((uint16_t)data[12] << 8) | data[13];
    if (ethertype != 0x0800U) {
        return false;
    }
    uint8_t ihl = (uint8_t)((data[14] & 0x0FU) * 4U);
    if (ihl < 20 || data[23] != 17 || len < (size_t)(14U + ihl + 4U)) {
        return false;
    }
    uint16_t sport = ((uint16_t)data[14 + ihl] << 8) | data[15 + ihl];
    uint16_t dport = ((uint16_t)data[16 + ihl] << 8) | data[17 + ihl];
    return (sport == 67 || sport == 68 || dport == 67 || dport == 68);
}

static ml353_rndis_tx_stat_t s_tx_stat;

/*
*********************************************************************************************************
*    函 数 名: ml353_rndis_get_tx_stat
*    功能说明: 复制发送计数，临界区不包含 USB 操作
*    形    参: 无
*    返 回 值: 自启动以来整个网卡的发送统计
*********************************************************************************************************
*/
ml353_rndis_tx_stat_t ml353_rndis_get_tx_stat(void)
{
    ml353_rndis_tx_stat_t stat;

    portENTER_CRITICAL(&s_state_mux);
    stat = s_tx_stat;
    portEXIT_CRITICAL(&s_state_mux);
    return stat;
}

/* 驱动层发送包装：统计帧数并透传给 iot_usbh_rndis 原始 transmit */
static esp_err_t rndis_driver_tx_counted(iot_eth_driver_t *driver, uint8_t *data, size_t len)
{
    s_tx_pkts++;
    if (rndis_eth_is_dhcp(data, len)) {
        s_tx_dhcp++;
    } else if (len >= 14 && data[12] == 0x08 && data[13] == 0x06) {
        s_tx_arp++;
    }
    int64_t start = esp_timer_get_time();
    esp_err_t ret = (s_orig_driver_tx != NULL) ? s_orig_driver_tx(driver, data, len) : ESP_ERR_INVALID_STATE;
    uint32_t elapsed = (uint32_t)(esp_timer_get_time() - start);
    portENTER_CRITICAL(&s_state_mux);
    s_tx_stat.submit_us += elapsed;
    if (ret == ESP_OK) {
        s_tx_stat.bytes += (uint32_t)len;
    } else {
        s_tx_stat.errors++;
    }
    portEXIT_CRITICAL(&s_state_mux);
    if (ret == ESP_OK) {
        s_tx_ok++;
    } else if (s_tx_pkts <= 8 || (s_tx_pkts % 20) == 0) {
        ESP_LOGW(TAG, "RNDIS driver tx failed: ret=%s len=%u total=%lu", esp_err_to_name(ret),
                 (unsigned)len, (unsigned long)s_tx_pkts);
    }
    return ret;
}

/* 输入路径包装：统计收到的以太网帧后送入本 RNDIS esp_netif（等价 iot_eth_netif_glue 的 eth_input_to_netif） */
static esp_err_t rndis_input_counted(iot_eth_handle_t handle, uint8_t *data, size_t len, void *user_data, void *info)
{
    (void)handle;
    (void)user_data;
    (void)info;
    s_rx_pkts++;
    if (rndis_eth_is_dhcp(data, len)) {
        s_rx_dhcp++;
    } else if (len >= 14 && data[12] == 0x08 && data[13] == 0x06) {
        s_rx_arp++;
    }
    if (s_rndis_netif == NULL) {
        if (data != NULL) {
            free(data);
        }
        return ESP_FAIL;
    }
    return esp_netif_receive(s_rndis_netif, data, len, NULL);
}

/*
*********************************************************************************************************
*    函 数 名: rndis_iot_event_cb
*    功能说明: IOT_ETH 事件回调：过滤本 RNDIS 实例的链路连接/断开事件，维护链路状态缓存
*********************************************************************************************************
*/
static void rndis_iot_event_cb(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg;
    if (base != IOT_ETH_EVENT || event_data == NULL || s_rndis_eth == NULL) {
        return;
    }
    if (*(iot_eth_handle_t *)event_data != s_rndis_eth) {
        return;                     /* 其他 iot_eth 实例事件，忽略 */
    }

    switch (event_id) {
        case IOT_ETH_EVENT_CONNECTED: {
            uint8_t mac[6] = {0};
            portENTER_CRITICAL(&s_state_mux);
            s_link_up = true;
            portEXIT_CRITICAL(&s_state_mux);
            if (iot_eth_get_addr(s_rndis_eth, mac) == ESP_OK) {
                portENTER_CRITICAL(&s_state_mux);
                memcpy(s_rndis_mac, mac, sizeof(s_rndis_mac));
                s_mac_valid = true;
                portEXIT_CRITICAL(&s_state_mux);
                ESP_LOGI(TAG, "RNDIS link up, MAC %02X:%02X:%02X:%02X:%02X:%02X",
                         mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
            } else {
                ESP_LOGI(TAG, "RNDIS link up");
            }
            break;
        }
        case IOT_ETH_EVENT_DISCONNECTED:
            portENTER_CRITICAL(&s_state_mux);
            s_link_up = false;
            s_ip_up = false;
            s_rndis_ip[0] = '\0';
            s_host_mac_valid = false;
            portEXIT_CRITICAL(&s_state_mux);
            ESP_LOGW(TAG, "RNDIS link down");
            break;
        case IOT_ETH_EVENT_START:
            ESP_LOGI(TAG, "RNDIS eth start");
            break;
        case IOT_ETH_EVENT_STOP:
            ESP_LOGI(TAG, "RNDIS eth stop");
            break;
        default:
            break;
    }
}

/*
*********************************************************************************************************
*    函 数 名: rndis_ip_event_cb
*    功能说明: IP 事件回调：只处理本 RNDIS esp_netif 的 GOT_IP / LOST_IP（与有线 ETH_DEF 严格隔离）
*********************************************************************************************************
*/
static void rndis_ip_event_cb(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (data == NULL) {
        return;
    }
    const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
    if (ev->esp_netif == NULL || ev->esp_netif != s_rndis_netif) {
        return;
    }

    if (id == IP_EVENT_ETH_GOT_IP) {
        portENTER_CRITICAL(&s_state_mux);
        snprintf(s_rndis_ip, sizeof(s_rndis_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        s_ip_up = true;
        s_link_up = true;
        portEXIT_CRITICAL(&s_state_mux);
        ESP_LOGI(TAG, "RNDIS DHCP got IP %s, gw " IPSTR ", mask " IPSTR,
                 s_rndis_ip, IP2STR(&ev->ip_info.gw), IP2STR(&ev->ip_info.netmask));
    } else if (id == IP_EVENT_ETH_LOST_IP) {
        portENTER_CRITICAL(&s_state_mux);
        s_ip_up = false;
        s_rndis_ip[0] = '\0';
        portEXIT_CRITICAL(&s_state_mux);
        ESP_LOGW(TAG, "RNDIS lost IP");
    }
}

/*
*********************************************************************************************************
*    函 数 名: ml353_rndis_init
*    功能说明: 安装 CDC 驱动（复用共享 USB Host）、RNDIS 驱动、iot_eth 与 esp_netif，并启动 netif glue
*    返 回 值: ESP_OK 成功；其余为对应安装步骤错误码
*********************************************************************************************************
*/
esp_err_t ml353_rndis_init(void)
{
    if (s_init_done) {
        return ESP_OK;
    }

    esp_err_t ret = esp_netif_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_init failed: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_event_loop_create_default failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 1. 共享 USB Host 库（peripheral_map = BIT0|BIT1，内部启动唯一 usb_host_lib_handle_events 任务） */
    ret = board_usb_host_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "board_usb_host_init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 2. 安装 CDC 驱动：skip_init_usb_host_driver=true，绝不自建 usb_lib_task 或重复 usb_host_install */
    if (!s_cdc_installed) {
        const usbh_cdc_driver_config_t cdc_cfg = {
            .task_stack_size = 4 * 1024,
            .task_priority = 6,
            .task_coreid = -1,
            .skip_init_usb_host_driver = true,
        };
        ret = usbh_cdc_driver_install(&cdc_cfg);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "usbh_cdc_driver_install failed: %s", esp_err_to_name(ret));
            return ret;
        }
        s_cdc_installed = true;
    }

    /* 3. 注册事件监听（须在 iot_eth_start 前完成，防止漏事件） */
    if (!s_evt_registered) {
        ret = esp_event_handler_register(IOT_ETH_EVENT, ESP_EVENT_ANY_ID, rndis_iot_event_cb, NULL);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "register IOT_ETH_EVENT failed: %s", esp_err_to_name(ret));
            return ret;
        }
        ret = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, rndis_ip_event_cb, NULL);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "register IP_EVENT_ETH_GOT_IP failed: %s", esp_err_to_name(ret));
            return ret;
        }
        ret = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_LOST_IP, rndis_ip_event_cb, NULL);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "register IP_EVENT_ETH_LOST_IP failed: %s", esp_err_to_name(ret));
            return ret;
        }
        s_evt_registered = true;
    }

    /* 4. 创建 RNDIS 协议驱动并安装 iot_eth 抽象层 */
    iot_usbh_rndis_config_t rndis_cfg = {
        .match_id_list = (usb_device_match_id_t *)s_rndis_match_id,
    };
    ret = iot_eth_new_usb_rndis(&rndis_cfg, &s_rndis_driver);
    if (ret != ESP_OK || s_rndis_driver == NULL) {
        ESP_LOGE(TAG, "iot_eth_new_usb_rndis failed: %s", esp_err_to_name(ret));
        return (ret != ESP_OK) ? ret : ESP_FAIL;
    }
    /* 包装底层驱动 transmit 以统计发送帧（须在 iot_eth_install/start 前替换） */
    if (s_orig_driver_tx == NULL) {
        s_orig_driver_tx = s_rndis_driver->transmit;
        s_rndis_driver->transmit = rndis_driver_tx_counted;
    }

    const iot_eth_config_t eth_cfg = {
        .driver = s_rndis_driver,
        .stack_input = NULL,
    };
    ret = iot_eth_install(&eth_cfg, &s_rndis_eth);
    if (ret != ESP_OK || s_rndis_eth == NULL) {
        ESP_LOGE(TAG, "iot_eth_install failed: %s", esp_err_to_name(ret));
        return (ret != ESP_OK) ? ret : ESP_FAIL;
    }

    /* 5. 创建标准以太网型 esp_netif（DHCP Client）。route_prio=30 小于有线 ETH_DEF 的 50，保持有线优先做默认路由 */
    static esp_netif_inherent_config_t s_inherent_cfg;
    s_inherent_cfg = (esp_netif_inherent_config_t)ESP_NETIF_INHERENT_DEFAULT_ETH();
    s_inherent_cfg.if_key = ML353_RNDIS_IF_KEY;
    s_inherent_cfg.if_desc = ML353_RNDIS_IF_DESC;
    s_inherent_cfg.route_prio = 30;
    uint8_t local_mac[6] = {0};
    if (esp_read_mac(local_mac, ESP_MAC_ETH) == ESP_OK) {
        local_mac[0] |= 0x02;         /* 本地管理地址兜底；IOT_ETH_EVENT_CONNECTED 时会换成模组真实 MAC */
        memcpy(s_inherent_cfg.mac, local_mac, 6);
    }

    esp_netif_config_t netif_cfg = {
        .base = &s_inherent_cfg,
        .driver = NULL,
        .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH,
    };
    s_rndis_netif = esp_netif_new(&netif_cfg);
    if (s_rndis_netif == NULL) {
        ESP_LOGE(TAG, "esp_netif_new RNDIS failed");
        return ESP_ERR_NO_MEM;
    }

    s_rndis_glue = iot_eth_new_netif_glue(s_rndis_eth);
    if (s_rndis_glue == NULL) {
        ESP_LOGE(TAG, "iot_eth_new_netif_glue failed");
        return ESP_ERR_NO_MEM;
    }
    ret = esp_netif_attach(s_rndis_netif, s_rndis_glue);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_attach failed: %s", esp_err_to_name(ret));
        return ret;
    }
    /* esp_netif_attach 后注册我们自己的输入统计包装（转发到 esp_netif_receive，与 glue 行为一致） */
    (void)iot_eth_update_input_path_info(s_rndis_eth, rndis_input_counted, NULL);

    s_init_done = true;
    ret = iot_eth_start(s_rndis_eth);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "iot_eth_start failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "USB RNDIS netif ready (if_key=%s, USB FS OTG1 GPIO26/27, DHCP client)", ML353_RNDIS_IF_KEY);
    return ESP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: ml353_rndis_is_up
*    功能说明: 查询 RNDIS 网卡是否已获得有效 IP
*********************************************************************************************************
*/
bool ml353_rndis_is_up(void)
{
    return s_ip_up && (s_rndis_ip[0] != '\0');
}

/*
*********************************************************************************************************
*    函 数 名: ml353_rndis_reset_lease
*    功能说明: 切换 SIM 卡后清除 RNDIS 网卡 DHCP 租约与缓存 IP：停掉 DHCP 客户端、清零网卡 IP 并清除缓存标志，
*              使 ml353_rndis_is_up() 返回 false，下次 ml353_rndis_connect() 重新拨号并获取新卡 IP
*    形    参: 无
*    返 回 值: ESP_OK 成功，ESP_ERR_INVALID_STATE 网卡未初始化
*********************************************************************************************************
*/
esp_err_t ml353_rndis_reset_lease(void)
{
    if (s_rndis_netif == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t stop_ret = esp_netif_dhcpc_stop(s_rndis_netif);
    s_ip_up = false;
    s_rndis_ip[0] = '\0';
    esp_netif_ip_info_t zero;
    memset(&zero, 0, sizeof(zero));
    esp_err_t set_ret = esp_netif_set_ip_info(s_rndis_netif, &zero);
    ESP_LOGI(TAG, "RNDIS lease cleared after SIM switch (dhcpc_stop=%s, clear_ip=%s)",
             esp_err_to_name(stop_ret), esp_err_to_name(set_ret));
    return ESP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: ml353_rndis_is_link_up
*    功能说明: 查询 RNDIS USB 链路连接状态
*********************************************************************************************************
*/
bool ml353_rndis_is_link_up(void)
{
    return s_link_up;
}

/*
*********************************************************************************************************
*    函 数 名: ml353_rndis_wait_ip
*    功能说明: 阻塞轮询等待 RNDIS 网卡获取到 IP（不占用锁，100ms 步进）
*    形    参: timeout_ms : 最长等待毫秒数
*    返 回 值: ESP_OK 已获取 IP；ESP_ERR_TIMEOUT 超时
*********************************************************************************************************
*/
esp_err_t ml353_rndis_kick_dhcp(void)
{
    if (s_rndis_netif == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* 关键修正：官方组件误把模组 CURRENT_ADDRESS 当作主机 MAC，DHCP 启动前改为 PERMANENT_ADDRESS 主机 MAC */
    uint8_t host_mac[6] = {0};
    if (rndis_get_host_mac(host_mac)) {
        esp_err_t mret = esp_netif_set_mac(s_rndis_netif, host_mac);
        if (mret != ESP_OK) {
            ESP_LOGW(TAG, "esp_netif_set_mac host MAC failed: %s", esp_err_to_name(mret));
        }
    }

    esp_netif_dhcp_status_t dstatus = ESP_NETIF_DHCP_INIT;
    (void)esp_netif_dhcpc_get_status(s_rndis_netif, &dstatus);
    esp_err_t ret_stop = esp_netif_dhcpc_stop(s_rndis_netif);
    esp_err_t ret_start = esp_netif_dhcpc_start(s_rndis_netif);
    ESP_LOGI(TAG, "RNDIS kick DHCP: netif_up=%d status=%d->%d (stop=%s, start=%s)",
             (int)esp_netif_is_netif_up(s_rndis_netif), (int)dstatus,
             (ret_start == ESP_OK) ? (int)ESP_NETIF_DHCP_STARTED : -1,
             esp_err_to_name(ret_stop), esp_err_to_name(ret_start));
    return ret_start;
}

esp_err_t ml353_rndis_wait_ip(uint32_t timeout_ms)
{
    if (ml353_rndis_is_up()) {
        return ESP_OK;
    }
    uint32_t t0 = rndis_now_ms();
    uint32_t next_log = 3000;    /* 首条统计在 3s 时打印，之后每 5s 一条 */
    uint32_t next_kick = 8000;   /* 8s 未拿到 IP 再补踢一次 DHCP */
    while (!ml353_rndis_is_up()) {
        uint32_t elapsed = rndis_now_ms() - t0;
        if (elapsed >= timeout_ms) {
            ESP_LOGW(TAG, "RNDIS wait IP timeout (%lu ms, link=%d, tx=%lu/ok=%lu/dhcp=%lu/arp=%lu, rx=%lu/dhcp=%lu/arp=%lu)",
                     (unsigned long)timeout_ms, (int)s_link_up,
                     (unsigned long)s_tx_pkts, (unsigned long)s_tx_ok, (unsigned long)s_tx_dhcp, (unsigned long)s_tx_arp,
                     (unsigned long)s_rx_pkts, (unsigned long)s_rx_dhcp, (unsigned long)s_rx_arp);
            return ESP_ERR_TIMEOUT;
        }
        if (elapsed >= next_kick) {
            ESP_LOGI(TAG, "RNDIS still no IP after %lu ms, kick DHCP again", (unsigned long)elapsed);
            (void)ml353_rndis_kick_dhcp();
            next_kick = elapsed + 10000;
        }
        if (elapsed >= next_log) {
            esp_netif_dhcp_status_t ds = ESP_NETIF_DHCP_INIT;
            (void)esp_netif_dhcpc_get_status(s_rndis_netif, &ds);
            ESP_LOGI(TAG, "RNDIS wait: link=%d netif_up=%d dhcp_st=%d tx=%lu/ok=%lu/dhcp=%lu rx=%lu/dhcp=%lu/arp=%lu",
                     (int)s_link_up, s_rndis_netif ? (int)esp_netif_is_netif_up(s_rndis_netif) : -1, (int)ds,
                     (unsigned long)s_tx_pkts, (unsigned long)s_tx_ok, (unsigned long)s_tx_dhcp,
                     (unsigned long)s_rx_pkts, (unsigned long)s_rx_dhcp, (unsigned long)s_rx_arp);
            next_log = elapsed + 5000;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return ESP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: ml353_rndis_get_ip
*    功能说明: 返回 RNDIS 网卡 IP 字符串（静态缓冲，未在线返回 "--"）
*********************************************************************************************************
*/
const char *ml353_rndis_get_ip(void)
{
    if (!ml353_rndis_is_up()) {
        return "--";
    }
    static char s_ip_copy[20];
    portENTER_CRITICAL(&s_state_mux);
    snprintf(s_ip_copy, sizeof(s_ip_copy), "%s", s_rndis_ip);
    portEXIT_CRITICAL(&s_state_mux);
    return s_ip_copy;
}

/*
*********************************************************************************************************
*    函 数 名: ml353_rndis_get_ifname
*    功能说明: 返回 RNDIS 网卡在 lwIP 中的接口名（形如 "en2"），供 SO_BINDTODEVICE / http_client 绑定使用
*    返 回 值: 网卡接口名指针；RNDIS 未就绪返回 NULL
*********************************************************************************************************
*/
const char *ml353_rndis_get_ifname(void)
{
    static char s_ifname[16];
    if (s_rndis_netif == NULL || !ml353_rndis_is_up()) {
        return NULL;
    }
    s_ifname[0] = '\0';
    if (esp_netif_get_netif_impl_name(s_rndis_netif, s_ifname) != ESP_OK || s_ifname[0] == '\0') {
        return NULL;
    }
    return s_ifname;
}

/*
*********************************************************************************************************
*    函 数 名: ml353_rndis_get_netif
*    功能说明: 返回 RNDIS 的 esp_netif 句柄（供 Web 查询网关/掩码等）
*********************************************************************************************************
*/
esp_netif_t *ml353_rndis_get_netif(void)
{
    return s_rndis_netif;
}

/*
*********************************************************************************************************
*    函 数 名: ml353_rndis_get_mac_str
*    功能说明: 返回 RNDIS 网卡 MAC 字符串（"xx:xx:xx:xx:xx:xx"），未获取到时返回 "--"
*********************************************************************************************************
*/
void ml353_rndis_get_mac_str(char *out, size_t out_size)
{
    if (out == NULL || out_size == 0) {
        return;
    }
    uint8_t mac[6] = {0};
    bool valid = false;
    portENTER_CRITICAL(&s_state_mux);
    if (s_mac_valid) {
        memcpy(mac, s_rndis_mac, sizeof(mac));
        valid = true;
    }
    portEXIT_CRITICAL(&s_state_mux);

    if (valid) {
        snprintf(out, out_size, "%02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        snprintf(out, out_size, "--");
    }
}
/******************************************  (END OF FILE) **********************************************/
