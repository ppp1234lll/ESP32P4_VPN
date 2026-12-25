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
*********************************************************************************************************
*/
#include "shell.h"
#include "esp_console.h"
#include "esp_err.h"
#include <stdio.h>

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
    {"eth",     "Show Ethernet and DHCP status", ethernet_status},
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

    /* 创建并启动 stdio REPL */
    ESP_ERROR_CHECK(esp_console_new_repl_stdio(&repl_config, &repl));
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
/******************************************  (END OF FILE) **********************************************/
