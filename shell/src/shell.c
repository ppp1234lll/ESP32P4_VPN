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
*********************************************************************************************************
*/
#include "shell.h"
#include "esp_console.h"
#include "esp_err.h"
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

#define SHELL_PROMPT                "esp32>"                                // 命令行提示符
#define SHELL_MAX_CMDLINE_LENGTH    (256)                                   // 单行命令最大长度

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
    if (argc == 1) {
        printf("ota_mode=%u upload_mode=%u\n",
               (unsigned)update_get_mode_function(), (unsigned)upload_get_mode_function());
        return 0;
    }
    if (argc == 2 && argv[1][0] >= '0' && argv[1][0] <= '2' && argv[1][1] == '\0') {
        uint8_t mode = (uint8_t)(argv[1][0] - '0');
        update_set_update_mode(mode);
        printf("ota_mode set to %u\n", (unsigned)mode);
        return 0;
    }
    printf("usage: ota [0|1|2]\n");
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
        .help = "Query or set OTA mode: ota [0|1|2] (0=off 1=lwip 2=gprs)",
        .func = shell_ota_mode,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&ota_cmd));

    const esp_console_cmd_t upload_cmd = {
        .command = "upload",
        .help = "Query or set log upload mode: upload [0|1|2] (0=off 1=lwip 2=gprs)",
        .func = shell_upload_mode,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&upload_cmd));

    /* 创建并启动 stdio REPL */
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&dev_config, &repl_config, &repl));
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
/******************************************  (END OF FILE) **********************************************/
