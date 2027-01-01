/*
*********************************************************************************************************
*    函 数 名: 交互式命令行模块
*    功能说明: shell.c；基于 ESP-IDF 内置 esp_console，输入命令文本执行对应外设测试函数
*    形    参: 无
*    返 回 值: 无
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；命令表注册各外设 test 命令，stdio REPL 交互
*        V1.1    2026-12-21   --       命令表按 main/config.h 的 configUSE_xxx 开关裁剪
*        V1.2    2026-12-21   --       删除 LED/KEY/TIMER/WDT/RTC/CTRL_UART/ML353/SHELL 开关，相应命令常驻注册
*        V1.3    2026-12-21   --       增加有线网络状态及网关连通性测试
*        V1.4    2026-12-25   --       更新 LED 开关与看门狗状态查询的帮助
*        V1.5    2026-12-25   --       增加 at 命令，向 4G 模组透传一条 AT 指令并打印应答，可指定超时毫秒数
*        V1.6    2026-12-26   --       增加业务调试命令：biz（链路/模组状态查询）、web（本地 Web 启停）、
*                                      ota（OTA/上传模式查询与触发）
*        V1.7    2026-12-28   --       eth 命令帮助文本更新为固定静态 IP 模式（DHCP 已删除）
*        V1.8    2026-12-28   --       at 命令应答缓冲 2048 → 4096 字节，可完整打印 AT+CLAC 支持指令表
*        V1.9    2026-12-31   --       增加 snap 命令：手动触发 USB 摄像头抓拍存 SD 卡并上传平台
*        V1.10   2026-12-31   --       snap 命令提示语与帮助说明按 configUSE_PHOTO_UPLOAD 宏区分（默认关闭上传，仅提示存 SD）
*        V1.11   2026-12-31   --       增加 cbdiag 控制板串口链路诊断命令（波特率/反相/补轮询/统计）
*        V1.12   2026-12-31   --       cbdiag 增加 seg 子命令：打印当前控制板上报段与合并 ERR 值
*        V1.13   2026-12-31   --       新增 tun 命令：查询 4G 隧道状态/并发路数/累计字节，支持 tun set <host> <port> [token]
*                                     修改隧道服务器参数并重连（现场排障与本地联调用）
*        V1.14   2026-12-31   --       tun speed 查询实际转发、压缩和 USB 发送统计，补全 tun lz 帮助
*        V1.15   2026-12-31   --       修正 tun 帮助文本：函数体已回退为 V2.3（仅支持查询与 tun set），
*                                      去掉帮助串中残留的 speed/lz 字样避免误导
*        V1.16   2027-01-01   --       新增 sim 命令：sim 查询当前/首选 SIM 卡槽，sim <1|2> 手动切换外置插卡/
*                                      贴片卡（与 Web 端 modem_sim1/modem_sim2 共用 gsm_request_sim_switch）
*        V1.17   2027-01-01   --       恢复 tun speed、tun lz 0/1，保留 SIM 切换命令
*        V1.18   2027-01-01   --       增加 tun tcp、signal、ping、lan 和 test 分段测速命令
*        V1.19   2027-01-01   --       扩展 ota 命令：无参打印 OTA 实时进度与运行/启动/下一分区；ota 0 安全取消；
*                                      ota 1/2 直接启动有线/4G 服务器升级并打印结果；新增 ota url <http://...>
*                                      [eth|gprs] 直拉标准 Demo.bin 与 ota server <ip> <port> 修改并持久化升级服务器；
*                                      命令行长度上限提至 384 以容纳较长 URL
*********************************************************************************************************
*/
#include "shell.h"
#include "esp_console.h"
#include "esp_err.h"
#include "esp_ota_ops.h"
#include "save.h"
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* 功能配置（位于 main 组件目录） */
#include "../../main/config.h"

/* 板级外设测试函数 */
#include "bsp_led.h"
#include "bsp_elock.h"
#include "bsp_key.h"
#include "bsp_rs485.h"
#include "bsp_timer.h"
#include "bsp_wdt.h"
#include "bsp_rtc.h"
#include "bsp_uart.h"

/* 外接器件测试函数 */
#include "gps.h"
#include "uvc.h"
#include "sdcard.h"
#include "ml353.h"
#include "ethernet.h"

/* 业务状态与本地服务接口 */
#include "esp_system.h"
#include "eth.h"
#include "gsm.h"
#include "local_web.h"
#include "update.h"
#include "upload.h"
#include "camera_photo.h"
#include "ctrl_board.h"
#include "com.h"
#include "app.h"
#include "cam_tunnel.h"

#define SHELL_PROMPT                "esp32>"                                // 命令行提示符
#define SHELL_MAX_CMDLINE_LENGTH    (384)                                   // 单行命令最大长度（容纳 ota url 参数）

/* 测试函数统一原型：无参无返回值 */
typedef void (*shell_test_fn_t)(void);

/* 命令表项 */
typedef struct
{
    const char *command;                                                     // 命令名
    const char *help;                                                        // 帮助文本
    shell_test_fn_t fn;                                                      // 对应测试函数
} shell_cmd_item_t;

/*
*********************************************************************************************************
*    函 数 名: shell_run_test
*    功能说明: 命令通用处理函数，调用 context 中保存的测试函数
*    形    参: context : 测试函数指针（shell_test_fn_t）
*              argc    : 参数个数（未使用）
*              argv    : 参数数组（未使用）
*    返 回 值: 0 = 执行成功
*********************************************************************************************************
*/
static int shell_run_test(void *context, int argc, char **argv)
{
    shell_test_fn_t fn = (shell_test_fn_t)context;

    (void)argc;
    (void)argv;

    if (fn != NULL)
    {
        fn();
    }

    return 0;
}

#if configUSE_SDCARD
/*
*********************************************************************************************************
*    函 数 名: shell_sdcard_test
*    功能说明: SD 卡测试包装，把 esp_err_t 返回值的函数适配为无返回值原型
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void shell_sdcard_test(void)
{
    (void)sdcard_test();
}
#endif

#if configUSE_UVC
/*
*********************************************************************************************************
*    函 数 名: shell_camera_snap_test
*    功能说明: 串口手动触发一次 USB 摄像头抓拍：保存 SD 卡（configUSE_PHOTO_UPLOAD=1 时同时异步上传平台）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void shell_camera_snap_test(void)
{
    int ret = camera_photo_trigger(CAMERA_PHOTO_SRC_SHELL);
    if (ret == 0)
    {
#if (configUSE_PHOTO_UPLOAD == 1)
        printf("snap accepted: capturing photo to SD card and uploading to platform...\r\n");
#else
        printf("snap accepted: capturing photo to SD card (photo upload disabled by configUSE_PHOTO_UPLOAD=0)\r\n");
#endif
    }
    else if (ret == -1)
    {
        printf("snap busy: camera photo task is running, please wait\r\n");
    }
    else
    {
        printf("snap rejected: camera not ready or task not started\r\n");
    }
}
#endif

/*
*********************************************************************************************************
*    函 数 名: shell_ml353_test
*    功能说明: 4G 模组测试包装，把 esp_err_t 返回值的函数适配为无返回值原型
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void shell_ml353_test(void)
{
    (void)ml353_test();
}

/*
*********************************************************************************************************
*    函 数 名: shell_ml353_at
*    功能说明: 向 4G 模组发送一条 AT 指令并打印应答，用于手动排查 SIM 卡、注册状态和厂商私有指令
*    形    参: argc : 参数个数，可选首参为超时毫秒数，其余拼接为 AT 指令
*              argv : 参数数组
*    返 回 值: 0 = 模组应答 OK，1 = 参数错误或模组应答失败
*********************************************************************************************************
*/
static int shell_ml353_at(int argc, char **argv)
{
    char cmd[SHELL_MAX_CMDLINE_LENGTH];
    /* AT+CLAC 支持指令表约 1.5~2.5 KB，缓冲放大到 4096 才能完整打印 */
    static char response[4096];
    uint32_t timeout_ms = ML353_AT_TIMEOUT_MS;
    int first = 1;
    size_t used = 0;

    /* 可选首参为超时毫秒数，便于发送切换 SIM 等耗时较长的指令 */
    if (argc >= 3 && strspn(argv[1], "0123456789") == strlen(argv[1]) &&
        atoi(argv[1]) > 0 && atoi(argv[1]) <= INT32_MAX)
    {
        timeout_ms = (uint32_t)atoi(argv[1]);
        first = 2;
    }

    if (argc <= first)
    {
        printf("usage: at [timeout_ms] <AT command>   e.g. at AT+CPIN?\n");
        return 1;
    }

    /* 各参数以空格拼接，ml353_at 校验指令必须以 AT 开头且不含回车换行 */
    for (int i = first; i < argc; i++)
    {
        int n = snprintf(cmd + used, sizeof(cmd) - used, "%s%s", i > first ? " " : "", argv[i]);
        if (n < 0 || (size_t)n >= sizeof(cmd) - used)
        {
            printf("command too long\n");
            return 1;
        }
        used += (size_t)n;
    }

    esp_err_t ret = ml353_at(cmd, response, sizeof(response), timeout_ms);
    if (ret == ESP_OK)
    {
        printf("%s\n", response[0] ? response : "OK");
        return 0;
    }
    printf("%s%s(%s)\n", response, response[0] ? "\n" : "", esp_err_to_name(ret));
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: shell_tun_status
*    功能说明: tun 命令：无参查询 4G 隧道状态/并发路数/累计字节；tun set <host> <port> [token] 修改隧道
*              服务器参数（enable=1，保存 NVS 并触发 cam_tunnel_reload 重连）
*    形    参: argc : 参数个数；argv : 参数数组
*    返 回 值: 0 = 成功，1 = 参数错误
*********************************************************************************************************
*/
static int shell_tun_status(int argc, char **argv)
{
    if (argc == 1) {
        uint32_t bytes = 0;
        uint8_t streams = 0;
        const char *st = "OFF";
        tunnel_param_t *tp = app_get_tunnel_param_function();

        cam_tunnel_get_stat(NULL, &bytes, &streams);
        switch (cam_tunnel_get_state()) {
            case CAM_TUNNEL_ST_WAIT_NET:   st = "WAIT_NET"; break;
            case CAM_TUNNEL_ST_CONNECTING: st = "CONNECTING"; break;
            case CAM_TUNNEL_ST_CONNECTED:  st = "CONNECTED"; break;
            case CAM_TUNNEL_ST_AUTH_FAIL:  st = "AUTH_FAIL"; break;
            case CAM_TUNNEL_ST_RETRY:      st = "RETRY"; break;
            default:                       st = "OFF"; break;
        }
        printf("tunnel: state=%s streams=%u bytes=%lu enable=%u host=%s port=%u\n",
               st, (unsigned)streams, (unsigned long)bytes,
               (unsigned)tp->enable, tp->host, (unsigned)tp->port);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "tcp")) {
        cam_tunnel_speed_t s = cam_tunnel_get_speed();
        printf("TCP t=%u id=%u valid=%u cwnd=%u wnd=%u flight=%u free=%u retry=%u rto=%u ack_kib=%u q=%u lz=%u\n",
               (unsigned)s.tick_ms, (unsigned)s.session, (unsigned)s.tcp.valid, (unsigned)s.tcp.cwnd,
               (unsigned)s.tcp.window, (unsigned)s.tcp.flight, (unsigned)s.tcp.free_bytes,
               (unsigned)s.tcp.retry, (unsigned)s.tcp.rto_ms, (unsigned)s.ack_kib,
               (unsigned)s.queued, (unsigned)s.lz_on);
        printf("PATH t=%u app=%u zin=%u zout=%u comp_us=%u tx=%u ack=%u usb=%u usb_us=%u err=%u busy=%u\n",
               (unsigned)s.tick_ms, (unsigned)s.app_bytes, (unsigned)s.lz_in, (unsigned)s.lz_out,
               (unsigned)s.comp_us, (unsigned)s.tx_bytes, (unsigned)s.tcp.ack_seq, (unsigned)s.usb_bytes,
               (unsigned)s.usb_us, (unsigned)s.usb_err, (unsigned)s.busy_total);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "signal")) {
        char response[128] = {0};
        if (ml353_at("AT+CESQ", response, sizeof(response), 2000) != ESP_OK) {
            return 1;
        }
        printf("SIGNAL %s\n", response);
        return 0;
    }
    if (argc >= 2 && (!strcmp(argv[1], "lan") || !strcmp(argv[1], "ping") || !strcmp(argv[1], "test"))) {
        return tunnel_diag_command(argc, argv);
    }
    if ((argc == 2) && (strcmp(argv[1], "speed") == 0)) {
        cam_tunnel_speed_t speed = cam_tunnel_get_speed();
        printf("KiB/s app=%u tx=%u rndis=%u lz=%u comp_ms=%u usb_ms=%u busy=%u err=%u q=%u\n",
               (unsigned)speed.app_kib, (unsigned)speed.tx_kib, (unsigned)speed.rndis_kib,
               (unsigned)speed.lz_on, (unsigned)speed.compression_ms, (unsigned)speed.submit_ms,
               (unsigned)speed.send_busy, (unsigned)speed.rndis_errors, (unsigned)speed.queued);
        return 0;
    }
    if ((argc == 3) && (strcmp(argv[1], "lz") == 0)) {
        /* tun lz 0: 临时不发 CAPS 走明文(测真实上行带宽/排障); tun lz 1: 恢复压缩 */
        if (strcmp(argv[2], "0") == 0) {
            cam_tunnel_set_lz(0);
            printf("tunnel lz disabled (plain DATA), reloading\n");
            return 0;
        }
        if (strcmp(argv[2], "1") == 0) {
            cam_tunnel_set_lz(1);
            printf("tunnel lz enabled, reloading\n");
            return 0;
        }
        printf("usage: tun lz <0|1>  (0=plain 1=compress)\n");
        return 1;
    }
    if (argc >= 4 && strcmp(argv[1], "set") == 0) {
        tunnel_param_t p = *app_get_tunnel_param_function();
        unsigned long port = strtoul(argv[3], NULL, 10);

        if ((port == 0) || (port > 65535) || (strlen(argv[2]) >= sizeof(p.host)) ||
            (strlen(argv[2]) == 0)) {
            printf("usage: tun set <host> <port> [token]\n");
            return 1;
        }
        memset(p.host, 0, sizeof(p.host));
        strncpy(p.host, argv[2], sizeof(p.host) - 1);
        p.port = (uint16_t)port;
        if (argc >= 5) {
            if (strlen(argv[4]) >= sizeof(p.token)) {
                printf("usage: tun set <host> <port> [token] (token < 32 chars)\n");
                return 1;
            }
            memset(p.token, 0, sizeof(p.token));
            strncpy(p.token, argv[4], sizeof(p.token) - 1);
        }
        p.enable = 1;
        app_set_tunnel_param_function(p);
        printf("tunnel set: %s:%u (enable=1), reloading\n", p.host, (unsigned)p.port);
        return 0;
    }
    printf("usage: tun [speed | tcp | signal | ping | lan <1-6> /static/... | test <1|2|4> | lz <0|1> | set <host> <port> [token]]\n");
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: shell_sim_ctrl
*    功能说明: sim 命令：无参查询当前实际卡槽与首选卡槽；sim 1 / sim 2 请求切换外置插卡 SIM1 / 贴片卡 SIM2
*              （异步由 gsm 任务执行切卡、NVS 持久化并重新初始化 4G 流程，过程见 4G 流程页/串口日志）
*    形    参: argc : 参数个数；argv : 参数数组
*    返 回 值: 0 = 成功，1 = 参数错误
*********************************************************************************************************
*/
static int shell_sim_ctrl(int argc, char **argv)
{
    if (argc == 1) {
        int slot = ml353_get_sim_slot();
        int pref = ml353_get_sim_pref();
        const char *slot_name = (slot == ML353_SIM_SLOT_SIM1) ? "SIM1 external USIM0"
                               : ((slot == ML353_SIM_SLOT_SIM2) ? "SIM2 onboard USIM1" : "unknown");
        const char *pref_name = (pref == ML353_SIM_SLOT_SIM1) ? "SIM1 external USIM0"
                               : ((pref == ML353_SIM_SLOT_SIM2) ? "SIM2 onboard USIM1" : "auto");
        printf("sim: current=%d (%s) pref=%d (%s)\n", slot, slot_name, pref, pref_name);
        return 0;
    }
    if (argc >= 2 && (strcmp(argv[1], "1") == 0 || strcmp(argv[1], "2") == 0)) {
        int slot = (argv[1][0] == '1') ? ML353_SIM_SLOT_SIM1 : ML353_SIM_SLOT_SIM2;
        gsm_request_sim_switch(slot);
        printf("sim switch requested: %s (USIM%d), see 4G flow log\n",
               slot == ML353_SIM_SLOT_SIM1 ? "SIM1 external" : "SIM2 onboard", slot);
        return 0;
    }
    printf("usage: sim [1|2]  (no arg = show slot/pref, 1 = external SIM1, 2 = onboard SIM2)\n");
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: shell_biz_status
*    功能说明: biz 命令：查询有线/4G 链路、CSQ、本地 Web、OTA 与上传模式及剩余堆内存
*    形    参: argc/argv 未使用
*    返 回 值: 0 = 成功
*********************************************************************************************************
*/
static int shell_biz_status(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("Local IP : %s\n", eth_get_local_ip_str());
    printf("ETH      : link=%u tcp=%u\n",
           (unsigned)eth_get_network_cable_status(), (unsigned)eth_get_tcp_status());
    printf("4G       : tcp=%u csq=%u\n",
           (unsigned)gsm_get_network_connect_status_function(), (unsigned)gprs_get_csq_function());
    printf("Web      : %s\n", local_web_is_running() ? "running" : "stopped");
    printf("OTA mode : %u (0=none 1=lwip 2=gprs), Upload mode: %u\n",
           (unsigned)update_get_mode_function(), (unsigned)upload_get_mode_function());
    printf("Heap free: %lu bytes\n", (unsigned long)esp_get_free_heap_size());
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: shell_web_ctrl
*    功能说明: web 命令：无参查询状态；web start 启动本地 HTTP 服务；web stop 停止服务
*    形    参: argc : 参数个数；argv : 参数数组
*    返 回 值: 0 = 成功，1 = 参数错误
*********************************************************************************************************
*/
static int shell_web_ctrl(int argc, char **argv)
{
    if (argc == 1) {
        printf("local web: %s\n", local_web_is_running() ? "running" : "stopped");
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "start") == 0) {
        esp_err_t ret = local_web_start();
        printf("local web start: %s\n", esp_err_to_name(ret));
        return (ret == ESP_OK) ? 0 : 1;
    }
    if (argc == 2 && strcmp(argv[1], "stop") == 0) {
        local_web_stop();
        printf("local web stopped\n");
        return 0;
    }
    printf("usage: web [start|stop]\n");
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: shell_ota_mode
*    功能说明: ota 命令：无参查询当前升级/上传模式；ota <0|1|2> 设置升级模式（0-停止 1-有线 2-4G）；
*              upload <0|1|2> 同理通过本命令第二参数形式或单独命令设置
*    形    参: argc/argv : 参数
*    返 回 值: 0 = 成功，1 = 参数错误
*********************************************************************************************************
*/
static int shell_ota_mode(int argc, char **argv)
{
    if (argc == 1)
    {
        update_progress_t p;
        update_get_progress(&p);
        const esp_partition_t *run_p = esp_ota_get_running_partition();
        const esp_partition_t *boot_p = esp_ota_get_boot_partition();
        const esp_partition_t *next_p = esp_ota_get_next_update_partition(NULL);
        struct update_addr *ota = (struct update_addr *)app_get_http_ota_function();
        printf("ota_mode=%u upload_mode=%u busy=%u state=%u percent=%u\n",
               (unsigned)update_get_mode_function(), (unsigned)upload_get_mode_function(),
               update_is_busy() ? 1U : 0U, (unsigned)p.state, (unsigned)p.percent);
        printf("progress: written=%lu total=%lu err=%u msg=%s\n",
               (unsigned long)p.written_bytes, (unsigned long)p.total_bytes,
               (unsigned)p.error_code, p.message);
        printf("part: run=%s boot=%s next=%s part_size=%lu\n",
               run_p ? run_p->label : "-", boot_p ? boot_p->label : "-",
               next_p ? next_p->label : "-", next_p ? (unsigned long)next_p->size : 0UL);
        if (ota != NULL)
        {
            printf("server: %u.%u.%u.%u:%lu\n", (unsigned)ota->ip[0], (unsigned)ota->ip[1],
                   (unsigned)ota->ip[2], (unsigned)ota->ip[3], (unsigned long)ota->port);
        }
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "0") == 0)
    {
        update_request_cancel();
        printf("ota cancel requested\n");
        return 0;
    }
    if (argc == 2 && (strcmp(argv[1], "1") == 0 || strcmp(argv[1], "2") == 0))
    {
        uint8_t mode = (uint8_t)(argv[1][0] - '0');
        esp_err_t r = update_start_server_ota(mode);
        printf("ota server start mode=%u ret=%s\n", (unsigned)mode, esp_err_to_name(r));
        return (r == ESP_OK) ? 0 : 1;
    }
    if (argc >= 3 && strcmp(argv[1], "url") == 0)
    {
        bool via_rndis = false;
        if (argc >= 4)
        {
            if (strcmp(argv[3], "gprs") == 0) via_rndis = true;
            else if (strcmp(argv[3], "eth") != 0)
            {
                printf("usage: ota url <http://.../Demo.bin> [eth|gprs]\n");
                return 1;
            }
        }
        else if (eth_get_network_cable_status() == 0)
        {
            via_rndis = true;
        }
        esp_err_t r = update_start_url_ota(argv[2], via_rndis);
        printf("ota url start ch=%s ret=%s\n", via_rndis ? "gprs" : "eth", esp_err_to_name(r));
        return (r == ESP_OK) ? 0 : 1;
    }
    if (argc == 4 && strcmp(argv[1], "server") == 0)
    {
        unsigned int a = 0, b = 0, c = 0, d = 0;
        int port = atoi(argv[3]);
        if (sscanf(argv[2], "%u.%u.%u.%u", &a, &b, &c, &d) != 4 ||
            a > 255U || b > 255U || c > 255U || d > 255U || port < 1 || port > 65535)
        {
            printf("invalid ip or port\n");
            return 1;
        }
        struct update_addr u = {{(uint8_t)a, (uint8_t)b, (uint8_t)c, (uint8_t)d}, (uint32_t)port};
        app_set_http_ota_function(u);
        save_stroage_update_addr(u.ip, u.port);
        printf("ota server saved: %u.%u.%u.%u:%d\n", a, b, c, d, port);
        return 0;
    }
    printf("usage:\n"
           "  ota                                     show OTA status/progress/partitions\n"
           "  ota <0|1|2>                             0=cancel, 1=eth server OTA, 2=4G server OTA\n"
           "  ota url <http://.../Demo.bin> [eth|gprs] stream standard .bin from URL\n"
           "  ota server <ip> <port>                  set & save OTA server IP/port\n");
    return 1;
}

/*******************************************************************************************************
*    函 数 名: shell_upload_mode
*    功能说明: shell_upload_mode（业务接口实现）
*    形    参: argc、argv
*    返 回 值: static int
*******************************************************************************************************/
static int shell_upload_mode(int argc, char **argv)
{
    if (argc == 1) {
        printf("upload_mode=%u\n", (unsigned)upload_get_mode_function());
        return 0;
    }
    if (argc == 2 && argv[1][0] >= '0' && argv[1][0] <= '2' && argv[1][1] == '\0') {
        uint8_t mode = (uint8_t)(argv[1][0] - '0');
        upload_set_upload_mode(mode);
        printf("upload_mode set to %u\n", (unsigned)mode);
        return 0;
    }
    printf("usage: upload [0|1|2]\n");
    return 1;
}

#if (configUSE_CTRL_BOARD == 1)
/*
*********************************************************************************************************
*    函 数 名: shell_cb_frame_task
*    功能说明: 在独立 8KB 栈任务中组一帧正常上报并打印（避免撑爆 Shell REPL 默认 4KB 栈）
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void shell_cb_frame_task(void *arg)
{
    uint8_t *frame = (uint8_t *)calloc(1, 2048);
    uint16_t flen = 0;

    (void)arg;
    if (frame != NULL)
    {
        com_report_normally_function(frame, &flen, 0xE2);
        printf("report len=%u: %s\n", (unsigned)flen, (const char *)frame);
        free(frame);
    }
    vTaskDelete(NULL);
}

/*
*********************************************************************************************************
*    函 数 名: shell_ctrl_board_diag
*    功能说明: 控制板串口链路诊断：cbdiag baud <bps> / cbdiag inv <0|1> / cbdiag poll / cbdiag stat
*    形    参: argc : 参数个数
*              argv : 参数数组
*    返 回 值: 0 = 执行成功
*********************************************************************************************************
*/
static int shell_ctrl_board_diag(int argc, char **argv)
{
    ctrl_board_stats_t st;

    if (argc >= 3 && strcmp(argv[1], "baud") == 0)
    {
        uint32_t baud = (uint32_t)atoi(argv[2]);
        if (ctrl_uart_set_baud(baud) == 0)
        {
            ctrl_board_reset_diag();
            printf("ctrl_board UART baud set to %lu\n", (unsigned long)baud);
        }
        else
        {
            printf("ctrl_board UART set baud failed\n");
        }
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "inv") == 0)
    {
        uint8_t inv = (uint8_t)atoi(argv[2]);
        if (ctrl_uart_set_inverse(inv) == 0)
        {
            ctrl_board_reset_diag();
            printf("ctrl_board UART inverse set to %u\n", (unsigned)inv);
        }
        else
        {
            printf("ctrl_board UART set inverse failed\n");
        }
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "poll") == 0)
    {
        ctrl_board_request_poll();
        printf("ctrl_board poll requested\n");
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "seg") == 0)
    {
        uint8_t seg[1024] = {0};
        char err_val[600] = {0};

        ctrl_board_append_report(seg, sizeof(seg));
        ctrl_board_build_err(err_val, sizeof(err_val));
        printf("mirror seg: %s\n", (const char *)seg);
        printf("ERR=%s;\n", err_val);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "frame") == 0)
    {
        /* 组一帧当前正常上报用于核对字段（不发送、不入队，独立 8KB 栈执行） */
        (void)xTaskCreate(shell_cb_frame_task, "cb_frame_diag", 8192, NULL, 5, NULL);
        return 0;
    }
    if (ctrl_board_stats(&st))
    {
        printf("ctrl_board: link=%u frames=%lu ok=%lu timeout=%lu crc=%lu tail=%lu long=%lu noise=%lu rx=%lu tx=%lu age=%lums\n",
               (unsigned)st.link_up, (unsigned long)st.frames, (unsigned long)st.poll_ok,
               (unsigned long)st.poll_timeout, (unsigned long)st.crc_err,
               (unsigned long)st.tail_err, (unsigned long)st.too_long,
               (unsigned long)st.noise, (unsigned long)st.rx_bytes,
               (unsigned long)st.tx_bytes, (unsigned long)st.age_ms);
    }
    else
    {
        printf("ctrl_board: not initialized\n");
    }
    return 0;
}
#endif

/* 命令表：输入命令名即执行对应测试函数；条目按 config.h 中的功能开关裁剪 */
static const shell_cmd_item_t s_test_cmds[] = {
    {"led",     "Toggle LED blinking on/off", (shell_test_fn_t)led_test},
#if configUSE_ELOCK
    {"elock",   "Run electronic lock test",  (shell_test_fn_t)elock_test},
#endif
    {"key",     "Run key test",              (shell_test_fn_t)key_test},
#if configUSE_RS485
    {"rs485",   "Run RS485 test",            (shell_test_fn_t)rs485_test},
#endif
    {"timer",   "Run timer test",            (shell_test_fn_t)timer_test},
    {"wdt",     "Start watchdog feeder or show status", (shell_test_fn_t)wdt_test},
    {"rtc",     "Run RTC test",              (shell_test_fn_t)rtc_test},
    {"uart",    "Run control-board UART test", (shell_test_fn_t)ctrl_uart_test},
#if configUSE_GPS
    {"gps",     "Run GPS test",              (shell_test_fn_t)gps_test},
#endif
#if configUSE_UVC
    {"uvc",     "Run USB camera test",       (shell_test_fn_t)uvc_test},
#if (configUSE_PHOTO_UPLOAD == 1)
    {"snap",    "Capture USB photo to SD and upload to platform", shell_camera_snap_test},
#else
    {"snap",    "Capture USB photo to SD (upload disabled)",      shell_camera_snap_test},
#endif
#endif
#if configUSE_SDCARD
    {"sdcard",  "Run SD card test",          shell_sdcard_test},
#endif
    {"ml353",   "Run 4G module test",        shell_ml353_test},
#if configUSE_LWIP
    {"eth",     "Show Ethernet link and static IP status", ethernet_status},
    {"ethping", "Ping the Ethernet gateway",     ethernet_test},
#endif
};

/*
*********************************************************************************************************
*    函 数 名: shell_init
*    功能说明: 注册 help 与各测试命令，在控制台 stdio 上创建并启动交互式命令行
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void shell_init(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    esp_console_dev_uart_config_t dev_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    size_t i;

    repl_config.prompt = SHELL_PROMPT;
    repl_config.task_stack_size = 6144;   /* 诊断命令涉及地址解析与 socket 调用 */
    repl_config.max_cmdline_length = SHELL_MAX_CMDLINE_LENGTH;

    /* 注册 help 命令 */
    esp_console_register_help_command();

    /* 注册各外设测试命令 */
    for (i = 0; i < sizeof(s_test_cmds) / sizeof(s_test_cmds[0]); i++)
    {
        esp_console_cmd_t cmd = {
            .command = s_test_cmds[i].command,
            .help = s_test_cmds[i].help,
            .func_w_context = shell_run_test,
            .context = (void *)s_test_cmds[i].fn,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmd));
    }

    /* 4G 模组 AT 指令透传，需带参数，单独注册 */
    const esp_console_cmd_t at_cmd = {
        .command = "at",
        .help = "Send one AT command to the 4G module, e.g. at [timeout_ms] AT+CPIN?",
        .func = shell_ml353_at,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&at_cmd));

    /* 4G 隧道状态/参数排障命令 */
    const esp_console_cmd_t tun_cmd = {
        .command = "tun",
        .help = "4G tunnel: tun [speed | tcp | signal | ping | lan <1-6> /static/... | test <1|2|4> | lz <0|1> | set <host> <port> [token]]",
        .func = shell_tun_status,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&tun_cmd));

    /* 4G SIM 卡槽查询与手动切换排障命令 */
    const esp_console_cmd_t sim_cmd = {
        .command = "sim",
        .help = "4G SIM slot: sim [1|2] (no arg=show, 1=external SIM1, 2=onboard SIM2)",
        .func = shell_sim_ctrl,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&sim_cmd));

    /* 业务状态与本地 Web / OTA / 上传控制命令 */
    const esp_console_cmd_t biz_cmd = {
        .command = "biz",
        .help = "Show business link status (ETH TCP, 4G CSQ/TCP, web, OTA/upload mode)",
        .func = shell_biz_status,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&biz_cmd));

    const esp_console_cmd_t web_cmd = {
        .command = "web",
        .help = "Query or control local HTTP server: web [start|stop]",
        .func = shell_web_ctrl,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&web_cmd));

    const esp_console_cmd_t ota_cmd = {
        .command = "ota",
        .help = "OTA: ota | ota 0(cancel) | ota 1(eth) | ota 2(gprs) | ota url <http://...> [eth|gprs] | ota server <ip> <port>",
        .func = shell_ota_mode,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&ota_cmd));

    const esp_console_cmd_t upload_cmd = {
        .command = "upload",
        .help = "Query or set log upload mode: upload [0|1|2] (0=off 1=lwip 2=gprs)",
        .func = shell_upload_mode,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&upload_cmd));

#if (configUSE_CTRL_BOARD == 1)
    const esp_console_cmd_t cbdiag_cmd = {
        .command = "cbdiag",
        .help = "Control-board UART diag: cbdiag [baud <bps>|inv <0|1>|poll|stat|seg|frame]",
        .func = shell_ctrl_board_diag,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&cbdiag_cmd));
#endif

    /* 创建并启动 stdio REPL */
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&dev_config, &repl_config, &repl));
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
/******************************************  (END OF FILE) **********************************************/
