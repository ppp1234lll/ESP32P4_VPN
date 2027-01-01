/*
*********************************************************************************************************
*    函 数 名: 有线以太网任务模块
*    功能说明: eth.c（有线 eth 任务层：只负责任务调度与状态编排，不实现具体协议功能）
*    形    参: V1.5
*    返 回 值: 调度 LWIP/ping、LWIP/tcp_client、LWIP/onvif、LWIP/snmp_udp、LWIP/udp_multicast、
*              LWIP/port_scan、LWIP/rtsp_client 以及有线 OTA/上传任务
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    参考工程初始版本
*        V1.3    2026-12-26   --       移植 ESP32-P4：底层改用 ethernet.c(EMAC+IP101) 与 BSD socket
*        V1.4   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h
*        V1.5   2026-12-28   --       功能下沉、eth 只留任务调度：Ping 拆至 LWIP/ping，TCP 客户端 socket 拆至
*                                     LWIP/tcp_client；ONVIF/SNMP/UDP 组播/端口扫描/RTSP 调度 LWIP 对应模块，
*                                     后台子任务回收统一在 eth 主循环执行
*        V1.6    2026-12-28   --       删除 DHCP 自动获取与网络复位 DHCP 重启逻辑，新增固定 IP/MAC 下发，
*                                     启动及参数变更（LWIP_RESET_ETH/LWIP_RESET_STACK）均直接应用静态地址
*        V1.7    2026-12-28   --       补 #include "onvif_tcp.h"，修复 onvif_tcp_* 系列函数隐式声明
*                                     （-Wimplicit-function-declaration）编译错误
*        V1.8    2026-12-28   --       修复 LAN 灯（GPIO4）仅平台 TCP 连上才亮的问题：对齐参考工程改为
*                                     链路 up 常亮、平台 TCP 已连接闪烁、拔网线熄灭；链路状态每轮按 netif up 实时同步
*        V1.9    2026-12-28   --       LAN 灯模式切换时打印串口日志（含 GPIO4 实际回读电平），便于现场核对是否生效
*********************************************************************************************************
*/
#include "main.h"
#include "eth.h"
#include "lwip_ping.h"
#include "tcp_client.h"
#include "snmp_udp.h"
#include "onvif.h"
#include "onvif_tcp.h"
#include "port_scan.h"
#include "udp_multicast.h"
#include "rtsp_task.h"
#include "lwip/sockets.h"
#include "esp_eth.h"

static volatile uint8_t s_netif_state = 0;          /* 网线链路状态：1-有链路 0-无链路 */
static volatile uint8_t s_tcp_cmd = 1;              /* 1-允许有线 TCP 通信 0-关闭 */
static volatile uint8_t s_net_reset = LWIP_RESET_NONE;
static volatile uint8_t s_tcp_conn_reset = 0;
static volatile uint8_t s_onvif_flag = ETH_ONVIF_END;
static volatile uint8_t s_snmp_flag = 0;
static uint8_t s_snmp_active = 0;                   /* 本轮 SNMP 请求已派发（边沿触发，防重复启动） */

/*
*********************************************************************************************************
*    函 数 名: eth_eth_event_handler
*    功能说明: 以太网事件回调：跟踪物理链路插拔状态并同步给 TCP 客户端模块
*    形    参: arg/base/id/data-事件参数
*    返 回 值: 无
*********************************************************************************************************
*/
static void eth_eth_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)data;
    if (base == ETH_EVENT) {
        if (id == ETHERNET_EVENT_CONNECTED) {
            s_netif_state = 1;
            led_control_function(LD_LAN, LD_ON);        /* 插网线链路连通立即点亮 LAN 灯 */
            tcp_client_set_link_state(1);
        } else if (id == ETHERNET_EVENT_DISCONNECTED) {
            s_netif_state = 0;
            led_control_function(LD_LAN, LD_OFF);       /* 拔网线熄灭 LAN 灯 */
            tcp_client_set_link_state(0);
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: eth_apply_static_ip_function
*    功能说明: 从本机网络参数（Flash 持久化的 local_ip_t）读取固定 IP/掩码/网关/DNS 与 MAC 并下发到网口
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void eth_apply_static_ip_function(void)
{
    struct local_ip_t *local = (struct local_ip_t *)app_get_local_network_function();
    if (local == NULL) return;

    if (ethernet_set_static_ip(local->ip, local->netmask, local->gateway, local->dns) == ESP_OK) {
        (void)ethernet_set_mac_address(local->mac);
    }
}

/*
*********************************************************************************************************
*    函 数 名: eth_network_reset_function
*    功能说明: 网络复位处理：关闭 TCP socket、重新应用固定 IP/MAC（不重启 DHCP），并通知 LWIP 各后台通信模块复位
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void eth_network_reset_function(void)
{
    if (s_net_reset != LWIP_RESET_NONE) {
        uint8_t reset_type = s_net_reset;
        s_net_reset = LWIP_RESET_NONE;
        tcp_client_close();
        tcp_client_request_reconnect(1000U);

        /* 复位关联 UDP/TCP 后台模块（参考 eth 网络复位同步重启组播/ONVIF/SNMP/RTSP） */
        udp_multicast_request_reset();
        onvif_udp_request_reset();
        onvif_tcp_request_reset();
        snmp_udp_request_reset();
        rtsp_thread_stop();

        if (reset_type == LWIP_RESET_ETH || reset_type == LWIP_RESET_STACK) {
            eth_apply_static_ip_function();
        }
    }
    if (s_tcp_conn_reset != 0) {
        s_tcp_conn_reset = 0;
        tcp_client_close();
        tcp_client_request_reconnect(0);
    }
}

/*
*********************************************************************************************************
*    函 数 名: eth_tcp_connect_control_function
*    功能说明: TCP 连接控制：仅将通信使能标志交给 LWIP/tcp_client 状态机处理
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void eth_tcp_connect_control_function(void)
{
    tcp_client_poll(s_tcp_cmd);
}

/*
*********************************************************************************************************
*    函 数 名: eth_carema_search_function
*    功能说明: ONVIF 摄像机搜索与 OSD 查询状态机（参考 eth_carema_search_function 的非阻塞任务编排）：
*              START 阶段调度 LWIP/onvif UDP 搜索 -> OSD 阶段调度 onvif_tcp 查询 -> END 结束
*    形    参: 无
*    返 回 值: 0-进行中/正常结束 负数-超时或无摄像机结束
*********************************************************************************************************
*/
int8_t eth_carema_search_function(void)
{
    static uint32_t carema_start_time = 0;
    static uint32_t carema_osd_time = 0;
    IPC_Info_t *ipc = onvif_get_ipc_param();

    if (s_netif_state == 0) return -1;

    switch (s_onvif_flag) {
        case ETH_ONVIF_START:
            if (carema_start_time == 0) {
                carema_start_time = (uint32_t)(esp_timer_get_time() / 1000);
            }
            /* 启动 ONVIF UDP 搜索任务（未运行时启动一次） */
            if (!onvif_udp_is_running() && onvif_udp_get_state() == LWIP_UDP_NO_CONNECT) {
                onvif_udp_start();
            }

            if (((uint32_t)(esp_timer_get_time() / 1000) - carema_start_time) >= 10000U) {     /* 10s 搜索超时 */
                onvif_udp_request_reset();
                s_onvif_flag = ETH_ONVIF_END;
                carema_start_time = 0;
                return -2;
            }
            if ((ipc->search_flag & ONVIF_END) == ONVIF_END) {
                onvif_udp_request_reset();
                s_onvif_flag = ETH_ONVIF_OSD;
                carema_osd_time = 0;
                carema_start_time = 0;
            }
            break;

        case ETH_ONVIF_OSD:
            if (ipc->ipc_num == 0) {
                carema_osd_time = 0;
                carema_start_time = 0;
                s_onvif_flag = ETH_ONVIF_END;
                return -3;
            }
            if (carema_osd_time == 0) carema_osd_time = (uint32_t)(esp_timer_get_time() / 1000);

            if (!onvif_tcp_is_running() && onvif_tcp_get_state() == LWIP_TCP_NO_CONNECT) {
                onvif_tcp_client_start();
            }

            if (((uint32_t)(esp_timer_get_time() / 1000) - carema_osd_time) >= 5000U) {        /* 5s OSD 查询超时 */
                onvif_tcp_request_reset();
                s_onvif_flag = ETH_ONVIF_END;
                carema_osd_time = 0;
                carema_start_time = 0;
                return -2;
            }
            if (onvif_tcp_get_ipc_read_status() == 2) {              /* OSD 查询完成 */
                onvif_tcp_request_reset();
                s_onvif_flag = ETH_ONVIF_END;
                carema_osd_time = 0;
                carema_start_time = 0;
            }
            break;

        default:
            break;
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: eth_snmp_schedule_function
*    功能说明: SNMP 查询请求调度：检测 s_snmp_flag 请求边沿后启动一次 LWIP/snmp_udp 查询任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void eth_snmp_schedule_function(void)
{
    if (s_snmp_flag == 0) {
        s_snmp_active = 0;
        return;
    }
    if (s_snmp_active) return;
    if (s_netif_state == 0) return;
    if (snmp_udp_is_running()) return;

    s_snmp_active = 1;
    snmp_start_function();
}

/*
*********************************************************************************************************
*    函 数 名: eth_camera_mode_poll_function
*    功能说明: 按摄像机检测模式周期调度在线状态检测：1-PING 2-端口扫描 3-RTSP
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void eth_camera_mode_poll_function(void)
{
    static uint32_t last_ping_check_ms = 0;
    uint8_t mode = app_get_carema_search_mode();
    uint8_t ip[4] = {0};

    if (s_netif_state == 0) return;

    switch (mode) {
        case 2:     /* IPC_PORT_SACN：常用端口扫描 */
            rtsp_thread_stop();
            port_scan_detection_function();
            break;

        case 3:     /* ETH_RTSP：RTSP OPTIONS 探测 */
            rtsp_thread_start();
            break;

        case 1:     /* IPC_PING：保持原 Ping 巡检行为（默认） */
        default:
            rtsp_thread_stop();
            if (s_onvif_flag != ETH_ONVIF_END) return;    /* ONVIF 搜索期间不重复巡检 */
            if (((uint32_t)(esp_timer_get_time() / 1000) - last_ping_check_ms) <= 30000U) return;
            last_ping_check_ms = (uint32_t)(esp_timer_get_time() / 1000);
            for (uint8_t i = 0; i < LWIP_ETH_MAX_CAMERAS; i++) {
                if (app_get_camera_function(ip, i) == 0 &&
                    !(ip[0] == 0 && ip[1] == 0 && ip[2] == 0 && ip[3] == 0)) {
                    uint32_t ip_u32 = 0;
                    memcpy(&ip_u32, ip, 4);
                    det_set_camera_status(i, (lwip_ping_once_ms(ip_u32, 300) >= 0) ?
                                          NET_STATUS_NORMAL : NET_STATUS_FAULT);
                }
                wdt_feed();
            }
            break;
    }
}

/*
*********************************************************************************************************
*    函 数 名: eth_task_function
*    功能说明: 有线以太网任务主循环：只做后台任务回收与各 LWIP 功能模块调度
*    形    参: 无
*    返 回 值: 无（永不返回）
*********************************************************************************************************
*/
void eth_task_function(void)
{
    static bool s_event_reg = false;
    static LED_STATUS s_lan_led_cur = (LED_STATUS)0xFF;     /* LAN 灯当前已下发模式（变化时才写） */

    (void)ethernet_init();
    eth_apply_static_ip_function();     /* 固定 IP 模式：确保参数区静态地址与 MAC 已下发 */
    if (!s_event_reg) {
        if (esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID,
                                       eth_eth_event_handler, NULL) == ESP_OK) {
            s_event_reg = true;
        }
    }

    for (;;) {
        /* 1. 回收已停止挂起的后台子任务栈与 TCB */
        update_lwip_delete();
        upload_lwip_delete();
        onvif_udp_delete();
        onvif_tcp_delete();
        snmp_delete();
        udp_multicast_delete();
        rtsp_delete();

        /* 2. 同步链路状态并刷新 LAN 灯（断链 LD_OFF、链路 up 常亮 LD_ON、平台 TCP 连通 LD_FLICKER） */
        esp_netif_t *nif = ethernet_get_netif();
        s_netif_state = (nif != NULL && esp_netif_is_netif_up(nif)) ? 1U : 0U;
        tcp_client_set_link_state(s_netif_state);
        LED_STATUS want_lan_led = (s_netif_state == 0) ? LD_OFF :
                                  ((eth_get_tcp_status() == LWIP_TCP_CONNECT) ? LD_FLICKER : LD_ON);
        if (want_lan_led != s_lan_led_cur) {
            s_lan_led_cur = want_lan_led;
            led_control_function(LD_LAN, want_lan_led);
            ESP_LOGI("eth", "LAN LED set to %s (netif_up=%d, GPIO4 level=%d)",
                     (want_lan_led == LD_OFF) ? "OFF" : (want_lan_led == LD_ON ? "ON" : "FLICKER"),
                     (int)s_netif_state, (int)gpio_get_level(GPIO_NUM_4));
        }

        /* 3. 网络复位与平台 TCP 客户端状态机 */
        eth_network_reset_function();
        eth_tcp_connect_control_function();

        /* 4. Ping 检测（主/备网关与远程指定 IP） */
        eth_ping_detection_function();
        eth_ping_remote_ip_function();

        /* 5. ONVIF 搜索状态机、摄像机按模式巡检与 SNMP 任务调度 */
        (void)eth_carema_search_function();
        eth_camera_mode_poll_function();
        eth_snmp_schedule_function();

        /* 6. UDP 组播链路维护（参考 eth 任务：网口在线时自动保持组播 socket 在线） */
        if (s_netif_state != 0 && udp_multicast_get_status() == LWIP_UDP_NO_CONNECT &&
            !udp_multicast_is_running()) {
            udp_multicast_start_function();
        }

        /* 7. 有线 OTA 与日志上传任务调度 */
        if (update_get_mode_function() == UPDATE_MODE_LWIP) update_lwip_task_create();
        if (upload_get_mode_function() == UPLOAD_MODE_LWIP) upload_lwip_task_create();

        wdt_feed();
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}

void eth_set_tcp_cmd(uint8_t cmd)
{
    s_tcp_cmd = cmd;
}

void eth_set_tcp_connect_reset(void)
{
    s_tcp_conn_reset = 1;
}

void eth_set_network_reset(void)
{
    s_net_reset = LWIP_RESET_STACK;
}

void eth_set_network_hw_reset(void)
{
    s_net_reset = LWIP_RESET_ETH;
}

void eth_set_udp_multicast_reset(void)
{
    udp_multicast_request_reset();
}

uint8_t eth_get_network_cable_status(void)
{
    return s_netif_state;
}

uint8_t eth_get_udp_status(void)
{
    return udp_multicast_get_status();
}

void eth_set_onvif_flag(uint8_t data)
{
    s_onvif_flag = data;
}

uint8_t eth_get_onvif_flag(void)
{
    return s_onvif_flag;
}

void eth_set_snmp_flag(uint8_t data)
{
    s_snmp_flag = data;
}

uint8_t eth_get_snmp_flag(void)
{
    return s_snmp_flag;
}

void eth_save_ipc_info(char *ip, uint8_t id)
{
    if (ip == NULL || id >= LWIP_ETH_MAX_CAMERAS) return;
    uint8_t ip_arr[4] = {0};
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (sscanf(ip, "%u.%u.%u.%u", &a, &b, &c, &d) == 4 && a < 256U && b < 256U && c < 256U && d < 256U) {
        ip_arr[0] = (uint8_t)a; ip_arr[1] = (uint8_t)b;
        ip_arr[2] = (uint8_t)c; ip_arr[3] = (uint8_t)d;
        app_set_camera_num_function(ip_arr, id);
    }
}

/******************************************  (END OF FILE) **********************************************/
