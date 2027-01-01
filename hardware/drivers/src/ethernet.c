/*
*********************************************************************************************************
*    模块名称: IP101 / IP101GR 有线以太网
*    功能说明: 参考 ESP-IDF ethernet/basic 和微雪 11_ethernetbasic，使用内置 IEEE 802.3 PHY 驱动
*    修改记录 :
*        V1.0    2026-12-21   --       RMII、DHCP、链路事件及网关 Ping 测试
*        V1.1    2026-12-26   --       新增 ethernet_get_netif / ethernet_get_eth_handle 供业务层 DHCP/Ping 使用
*        V1.2    2026-12-28   --       删除 DHCP 客户端自动获取（初始化即关闭 DHCP，插拔网线不再重启 DHCP），
*                                      新增 ethernet_set_static_ip / ethernet_set_mac_address 固定参数配置
*        V1.3    2026-12-31   --       新增 ethernet_get_mac 读取当前以太网 MAC（业务上报直接调用，不再经兼容层）
*        V1.4    2026-12-31   --       大接收帧转存 PSRAM，避免多路 TCP 接收队列占满内部 RAM
*********************************************************************************************************
*/
#include "ethernet.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_mac.h"
#include "esp_heap_caps.h"
#include "ping/ping_sock.h"

static const char *TAG = "ethernet";
static esp_eth_handle_t s_eth;
static esp_netif_t *s_netif;
static atomic_bool s_pinging;

#if CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP && !CONFIG_ESP_NETIF_L2_TAP
/*
*********************************************************************************************************
*    函 数 名: ethernet_input_psram
*    功能说明: EMAC 已从 DMA 拷出普通 malloc 帧。lwIP 零拷贝接收会一直持有该帧直到应用读取，
*              大帧转存到 PSRAM 后交给原 netif，保留原 glue 的 free 回调。小帧及分配失败时原样提交。
*    形    参: handle - 驱动句柄  buffer/length - 以太网帧  priv - 网卡  info - 扩展信息
*    返 回 值: esp_netif_receive 的处理结果
*********************************************************************************************************
*/
static esp_err_t ethernet_input_psram(esp_eth_handle_t handle, uint8_t *buffer, uint32_t length,
                                      void *priv, void *info)
{
    (void)handle;
    (void)info;
    if (length > 256u && buffer != NULL)
    {
        uint8_t *frame = heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (frame != NULL)
        {
            memcpy(frame, buffer, length);
            free(buffer);
            buffer = frame;
        }
    }
    return esp_netif_receive((esp_netif_t *)priv, buffer, length, NULL);
}
#endif

/*
*********************************************************************************************************
*    函 数 名: print_ipv4
*    功能说明: 输出有线接口的 IPv4、子网掩码、默认网关和主 DNS
*********************************************************************************************************
*/
static void print_ipv4(const esp_netif_ip_info_t *info)
{
    ESP_LOGI(TAG, "IP " IPSTR "  mask " IPSTR "  gateway " IPSTR,
             IP2STR(&info->ip), IP2STR(&info->netmask), IP2STR(&info->gw));
    esp_netif_dns_info_t dns;
    if (esp_netif_get_dns_info(s_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
        dns.ip.type == ESP_IPADDR_TYPE_V4 && dns.ip.u_addr.ip4.addr != 0)
    {
        ESP_LOGI(TAG, "DNS " IPSTR, IP2STR(&dns.ip.u_addr.ip4));
    }
}

/* ***************************** 显示链路协商结果 ***************************** */
static void print_link(void)
{
    eth_speed_t speed;
    eth_duplex_t duplex;
    if (esp_eth_ioctl(s_eth, ETH_CMD_G_SPEED, &speed) == ESP_OK &&
        esp_eth_ioctl(s_eth, ETH_CMD_G_DUPLEX_MODE, &duplex) == ESP_OK)
    {
        ESP_LOGI(TAG, "Link up: %d Mbps, %s duplex", speed == ETH_SPEED_100M ? 100 : 10,
                 duplex == ETH_DUPLEX_FULL ? "full" : "half");
    }
}

/*
*********************************************************************************************************
*    函 数 名: ethernet_event
*    功能说明: 仅处理本接口的事件。固定 IP 模式下插拔网线由 ESP-NETIF 直接重发静态地址。
*********************************************************************************************************
*/
static void ethernet_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == ETH_EVENT && *(esp_eth_handle_t *)data == s_eth)
    {
        if (id == ETHERNET_EVENT_CONNECTED)
        {
            print_link();
        }
        else if (id == ETHERNET_EVENT_DISCONNECTED)
        {
            ESP_LOGI(TAG, "Link down");
        }
    }
    else if (base == IP_EVENT && (id == IP_EVENT_ETH_GOT_IP || id == IP_EVENT_ETH_LOST_IP))
    {
        const ip_event_got_ip_t *event = data;
        if (event->esp_netif == s_netif)
        {
            if (id == IP_EVENT_ETH_GOT_IP)
            {
                print_ipv4(&event->ip_info);
            }
            else
            {
                ESP_LOGW(TAG, "IPv4 address lost");
            }
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: ethernet_init
*    功能说明: 初始化 TCP/IP 栈和默认事件循环，安装本板的 RMII 接口，关闭 DHCP 客户端（固定 IP 模式）
*    返 回 值: ESP_OK 表示网口已启动，下发固定 IP 并链路连通后 ethernet_get_ip() 返回 ESP_OK
*********************************************************************************************************
*/
esp_err_t ethernet_init(void)
{
    if (s_eth)
    {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "lwIP init failed");
    esp_err_t ret = esp_event_loop_create_default();
    ESP_RETURN_ON_FALSE(ret == ESP_OK || ret == ESP_ERR_INVALID_STATE, ret, TAG, "Event loop init failed");

    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_esp32_emac_config_t emac = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac.smi_gpio.mdc_num = GPIO_NUM_49;
    emac.smi_gpio.mdio_num = GPIO_NUM_51;       // GPIO52 留给 RS485_RE
    emac.interface = EMAC_DATA_INTERFACE_RMII;
    emac.clock_config.rmii.clock_mode = EMAC_CLK_EXT_IN;
    emac.clock_config.rmii.clock_gpio = GPIO_NUM_32;
    emac.emac_dataif_gpio.rmii.crs_dv_num = GPIO_NUM_28;
    emac.emac_dataif_gpio.rmii.rxd0_num = GPIO_NUM_29;
    emac.emac_dataif_gpio.rmii.rxd1_num = GPIO_NUM_30;
    emac.emac_dataif_gpio.rmii.tx_en_num = GPIO_NUM_33;
    emac.emac_dataif_gpio.rmii.txd0_num = GPIO_NUM_34;
    emac.emac_dataif_gpio.rmii.txd1_num = GPIO_NUM_35;

    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = ESP_ETH_PHY_ADDR_AUTO;
    phy_cfg.reset_gpio_num = GPIO_NUM_50;
    phy_cfg.autonego_timeout_ms = 0;              // 启动协商后由驱动定时检查链路，未插网线时不阻塞 shell
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac, &mac_cfg);
    ESP_RETURN_ON_FALSE(mac, ESP_FAIL, TAG, "EMAC init failed");
    esp_eth_phy_t *phy = esp_eth_phy_new_generic(&phy_cfg);
    esp_eth_netif_glue_handle_t glue = NULL;
    esp_event_handler_instance_t eth_handler = NULL, ip_handler = NULL;
    ESP_GOTO_ON_FALSE(phy, ESP_ERR_NO_MEM, fail, TAG, "PHY allocation failed");
    esp_eth_config_t driver = ETH_DEFAULT_CONFIG(mac, phy);
    ESP_GOTO_ON_ERROR(esp_eth_driver_install(&driver, &s_eth), fail, TAG, "Check IP101, MDIO and REF_CLK");

    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_ETH();
    s_netif = esp_netif_new(&cfg);
    ESP_GOTO_ON_FALSE(s_netif, ESP_FAIL, fail, TAG, "Netif creation failed");
    glue = esp_eth_new_netif_glue(s_eth);
    ESP_GOTO_ON_FALSE(glue, ESP_FAIL, fail, TAG, "Netif glue creation failed");
    ESP_GOTO_ON_ERROR(esp_netif_attach(s_netif, glue), fail, TAG, "Netif attach failed");
#if CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP && !CONFIG_ESP_NETIF_L2_TAP
    ESP_GOTO_ON_ERROR(esp_eth_update_input_path_info(s_eth, ethernet_input_psram, s_netif),
                      fail, TAG, "Ethernet RX path failed");
#endif

    /* 固定 IP 模式：立即关闭 DHCP 客户端（dhcpc_status 置为 STOPPED，后续插拔网线事件不会再启动 DHCP） */
    esp_err_t dhcp_ret = esp_netif_dhcpc_stop(s_netif);
    if (dhcp_ret != ESP_OK && dhcp_ret != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED)
    {
        ESP_LOGW(TAG, "DHCP client stop warning: %s", esp_err_to_name(dhcp_ret));
    }

    ESP_GOTO_ON_ERROR(esp_event_handler_instance_register(ETH_EVENT, ESP_EVENT_ANY_ID, ethernet_event,
                      NULL, &eth_handler), fail, TAG, "ETH event registration failed");
    ESP_GOTO_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, ethernet_event,
                      NULL, &ip_handler), fail, TAG, "IP event registration failed");
    ret = esp_eth_start(s_eth);
    if (ret != ESP_OK)
    {
        /* esp_eth_start 在 PHY 协商前已切到启动状态，失败也需先恢复停止状态。 */
        ESP_LOGE(TAG, "Ethernet start failed: %s", esp_err_to_name(ret));
        (void)esp_eth_stop(s_eth);
        goto fail;
    }
    ESP_LOGI(TAG, "RMII started, static IP mode (DHCP disabled)");
    return ESP_OK;

fail:
    /* 仅撤销本次创建的对象，保留其他接口共用的 lwIP 和事件循环。 */
    if (ip_handler)
    {
        esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, ip_handler);
    }
    if (eth_handler)
    {
        esp_event_handler_instance_unregister(ETH_EVENT, ESP_EVENT_ANY_ID, eth_handler);
    }
    if (glue)
    {
        esp_eth_del_netif_glue(glue);
    }
    if (s_netif)
    {
        esp_netif_destroy(s_netif);
        s_netif = NULL;
    }
    if (s_eth)
    {
        esp_eth_driver_uninstall(s_eth);
        s_eth = NULL;
    }
    if (phy)
    {
        phy->del(phy);
    }
    mac->del(mac);
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: ethernet_set_static_ip
*    功能说明: 下发固定 IPv4、子网掩码、网关和 DNS（内部确保 DHCP 客户端停止，不依赖路由器自动分配）
*    形    参: ip/netmask/gateway/dns 均为 4 字节数组（a.b.c.d 顺序）；gateway/dns 可传 NULL
*    返 回 值: ESP_OK 成功，其它 esp_err_t 失败
*********************************************************************************************************
*/
esp_err_t ethernet_set_static_ip(const uint8_t ip[4], const uint8_t netmask[4],
                                const uint8_t gateway[4], const uint8_t dns[4])
{
    if (s_netif == NULL || ip == NULL || netmask == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t ip_addr = 0, mask_addr = 0;
    memcpy(&ip_addr, ip, 4);
    memcpy(&mask_addr, netmask, 4);
    if (ip_addr == 0 || mask_addr == 0)
    {
        ESP_LOGW(TAG, "Invalid static IP or netmask (zero)");
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = esp_netif_dhcpc_stop(s_netif);
    if (ret != ESP_OK && ret != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED)
    {
        ESP_LOGE(TAG, "Stop DHCP before static IP failed: %s", esp_err_to_name(ret));
        return ret;
    }

    esp_netif_ip_info_t info = {0};
    memcpy(&info.ip.addr, ip, 4);
    memcpy(&info.netmask.addr, netmask, 4);
    if (gateway != NULL)
    {
        memcpy(&info.gw.addr, gateway, 4);
    }
    ESP_RETURN_ON_ERROR(esp_netif_set_ip_info(s_netif, &info), TAG, "Set static IP failed");

    /* esp_netif_set_ip_info 会清空旧 DNS，必须在此之后单独下发 DNS */
    if (dns != NULL)
    {
        uint32_t dns_addr = 0;
        memcpy(&dns_addr, dns, 4);
        esp_netif_dns_info_t dns_info = {0};
        dns_info.ip.type = ESP_IPADDR_TYPE_V4;
        dns_info.ip.u_addr.ip4.addr = (dns_addr != 0) ? dns_addr : info.gw.addr;
        if (dns_info.ip.u_addr.ip4.addr != 0)
        {
            (void)esp_netif_set_dns_info(s_netif, ESP_NETIF_DNS_MAIN, &dns_info);
        }
    }

    ESP_LOGI(TAG, "Static IP " IPSTR "  mask " IPSTR "  gateway " IPSTR,
             IP2STR(&info.ip), IP2STR(&info.netmask), IP2STR(&info.gw));
    return ESP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: ethernet_set_mac_address
*    功能说明: 设置有线网口 MAC 地址（写入 EMAC 硬件寄存器并同步 netif，与当前 MAC 相同则不重复写）
*********************************************************************************************************
*/
esp_err_t ethernet_set_mac_address(const uint8_t mac[6])
{
    if (s_eth == NULL || s_netif == NULL || mac == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t zero[6] = {0};
    if (memcmp(mac, zero, 6) == 0 || (mac[0] & 0x01U) != 0)
    {
        ESP_LOGW(TAG, "Invalid unicast MAC address");
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t cur[6] = {0};
    if (esp_eth_ioctl(s_eth, ETH_CMD_G_MAC_ADDR, cur) == ESP_OK && memcmp(cur, mac, 6) == 0)
    {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(s_eth, ETH_CMD_S_MAC_ADDR, (void *)mac), TAG, "Set EMAC MAC failed");
    (void)esp_netif_set_mac(s_netif, (uint8_t *)mac);
    ESP_LOGI(TAG, "MAC set to " MACSTR, MAC2STR(mac));
    return ESP_OK;
}

/* ***************************** 查询当前有线网口地址（固定 IP，非 DHCP 租约） ***************************** */
esp_err_t ethernet_get_ip(esp_netif_ip_info_t *info)
{
    if (!info)
    {
        return ESP_ERR_INVALID_ARG;
    }
    *info = (esp_netif_ip_info_t){0};
    if (!s_netif || !esp_netif_is_netif_up(s_netif))
    {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = esp_netif_get_ip_info(s_netif, info);
    if (ret != ESP_OK)
    {
        return ret;
    }
    return info->ip.addr ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_netif_t *ethernet_get_netif(void)
{
    return s_netif;
}

void *ethernet_get_eth_handle(void)
{
    return (void *)s_eth;
}

/*
*********************************************************************************************************
*    函 数 名: ethernet_get_mac
*    功能说明: 读取当前以太网 MAC 地址（EMAC 驱动未就绪时回退 eFuse 中的出厂 MAC）
*    形    参: @mac : 输出 6 字节 MAC
*    返 回 值: ESP_OK 成功，其它失败
*********************************************************************************************************
*/
esp_err_t ethernet_get_mac(uint8_t mac[6])
{
    if (mac == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_eth != NULL && esp_eth_ioctl(s_eth, ETH_CMD_G_MAC_ADDR, mac) == ESP_OK)
    {
        return ESP_OK;
    }
    return esp_read_mac(mac, ESP_MAC_ETH);
}

/* ***************************** shell 命令 eth，显示网口状态 ***************************** */
void ethernet_status(void)
{
    if (!s_eth)
    {
        ESP_LOGW(TAG, "Ethernet not initialized");
        return;
    }
    uint8_t mac[6];
    uint32_t addr;
    if (esp_eth_ioctl(s_eth, ETH_CMD_G_MAC_ADDR, mac) == ESP_OK &&
        esp_eth_ioctl(s_eth, ETH_CMD_G_PHY_ADDR, &addr) == ESP_OK)
    {
        ESP_LOGI(TAG, "MAC " MACSTR "  PHY address %" PRIu32, MAC2STR(mac), addr);
    }
    if (!esp_netif_is_netif_up(s_netif))
    {
        ESP_LOGI(TAG, "Link down");
        return;
    }
    print_link();
    esp_netif_ip_info_t info;
    if (ethernet_get_ip(&info) == ESP_OK)
    {
        print_ipv4(&info);
    }
    else
    {
        ESP_LOGI(TAG, "Static IP not ready (link down or unset)");
    }
}

/* ***************************** 打印应答统计并释放 Ping 会话 ***************************** */
static void ping_done(esp_ping_handle_t handle, void *arg)
{
    uint32_t sent = 0, received = 0;
    esp_ping_get_profile(handle, ESP_PING_PROF_REQUEST, &sent, sizeof(sent));
    esp_ping_get_profile(handle, ESP_PING_PROF_REPLY, &received, sizeof(received));
    ESP_LOGI(TAG, "Gateway ping: %" PRIu32 " sent, %" PRIu32 " received", sent, received);
    esp_ping_delete_session(handle);
    atomic_store(&s_pinging, false);
}

/* ***************************** shell 命令 ethping，绑定有线接口异步测试网关 ***************************** */
void ethernet_test(void)
{
    esp_netif_ip_info_t info;
    if (ethernet_get_ip(&info) != ESP_OK || !info.gw.addr)
    {
        ESP_LOGW(TAG, "No Ethernet gateway, run eth to check link and static IP");
        return;
    }
    int index = esp_netif_get_netif_impl_index(s_netif);
    if (index <= 0 || atomic_exchange(&s_pinging, true))
    {
        ESP_LOGW(TAG, "Interface unavailable or ping already running");
        return;
    }
    esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
    config.count = 3;
    config.interface = index;
    ip_addr_set_ip4_u32(&config.target_addr, info.gw.addr);
    esp_ping_callbacks_t callbacks = { .on_ping_end = ping_done };
    esp_ping_handle_t handle = NULL;
    esp_err_t ret = esp_ping_new_session(&config, &callbacks, &handle);
    if (ret == ESP_OK)
    {
        ESP_LOGI(TAG, "Pinging " IPSTR, IP2STR(&info.gw));
        ret = esp_ping_start(handle);
        if (ret != ESP_OK)
        {
            esp_ping_delete_session(handle);
        }
    }
    if (ret != ESP_OK)
    {
        atomic_store(&s_pinging, false);
        ESP_LOGE(TAG, "Ping failed: %s", esp_err_to_name(ret));
    }
}
/******************************************  (END OF FILE) **********************************************/
