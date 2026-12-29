/*
*********************************************************************************************************
*    函 数 名: main.c
*    功能说明: 应用入口
*    形    参: V1.0
*    返 回 值: 无
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-19   --       建立文件；LED、电磁锁、按键初始化与测试
*        V1.1    2026-12-21   --       增加 RS485、定时器、看门狗、USB 摄像头的初始化与测试
*        V1.2    2026-12-21   --       增加 RTC 的初始化与测试
*        V1.3    2026-12-21   --       增加控制板串口的初始化与测试
*        V1.4    2026-12-21   --       增加北斗GPS串口的初始化与测试
*        V1.5    2026-12-21   --       北斗GPS驱动改用 espp/gps 组件，代码移入 drivers 目录
*        V1.6    2026-12-21   --       增加交互式命令行（shell），注册各外设测试命令
*        V1.7    2026-12-21   --       各外设 test 移入 shell 命令按需执行，app_main 只保留初始化
*        V1.8    2026-12-21   --       增加芯片基础信息与配置信息打印（中文）
*        V1.9    2026-12-21   --       芯片信息打印移入 hardware/bsp/bsp_chip_info，main.c 只调用
*        V1.10   2026-12-21   --       新增 main.h/config.h，头文件统一由 main.h 汇总，初始化按 config.h 开关裁剪
*        V1.11   2026-12-21   --       删除 LED/KEY/WDT/RTC/CTRL_UART/ML353/SHELL 功能开关，相应初始化常驻执行
*        V1.12   2026-12-21   --       启动 IP101 有线网口，由 lwIP 异步获取 IPv4
*        V1.13   2026-12-26   --       shell_init 后调用 start_task_create() 启动参考业务任务族；
*                                      保留 wdt_test 周期喂狗兼容无业务时硬件看门狗需求
*        V1.14   2026-12-28   --       有线网口删除 DHCP 自动获取，ethernet_init 即关闭 DHCP，固定 IP 由参数加载后下发
*        V1.15   2026-12-28   --       ethernet_init 提前到 ml353_init 之前执行，确保默认事件循环先就绪
*********************************************************************************************************
*/
#include "main.h"
#include "start.h"

/*
*********************************************************************************************************
*    函 数 名: app_main
*    功能说明: 应用入口，打印芯片信息并初始化板载外设、SD 卡及 ML353，随后启动交互式命令行，
*              各外设测试通过 shell 命令按需执行；各模块是否参与由 config.h 中的 configUSE_xxx 控制
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void app_main(void)
{
#if configUSE_CHIP_INFO
    bsp_print_chip_info();           // 打印芯片基础信息与配置信息
#endif
    bsp_InitLed();                   // LED初始化
#if configUSE_ELOCK
    elock_init();                    // 电磁锁初始化
#endif
    bsp_InitKey();                   // 按键与PWR检测初始化
#if configUSE_SDCARD || configUSE_RS485
    (void)sdcard_init();             // 先开启 SD 卡和 RS485 共用的 VDD_IO_5
#endif
#if configUSE_RS485
    rs485_init();                    // RS485初始化
#endif
    wdt_init();                      // 看门狗初始化（硬件+软件）
#if configUSE_WDT_TEST
    wdt_test();                      // 临时保留：周期喂硬件看门狗，正式喂狗任务完成后置 0
#endif
#if configUSE_LWIP
    ESP_ERROR_CHECK_WITHOUT_ABORT(ethernet_init()); // 启动 RMII 网口并关闭 DHCP（同时就绪默认事件循环，须早于 ml353_init）
#endif
    (void)ml353_init();              // 4G 模组初始化（内部亦兜底确保默认事件循环已创建）
#if configUSE_UVC
    uvc_init();                      // USB摄像头初始化
#endif
    bsp_InitRtc();                   // RTC初始化
    ctrl_uart_init();                // 控制板串口初始化
#if configUSE_GPS
    gps_init();                      // 北斗GPS串口初始化
#endif
    shell_init();                    // 交互式命令行（输入命令执行对应测试函数）
    start_task_create();             // 启动业务参数/日志/平台TCP/4G/RS485/Web/OTA 任务
}
/******************************************  (END OF FILE) **********************************************/
