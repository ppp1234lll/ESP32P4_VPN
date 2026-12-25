/*
*********************************************************************************************************
*    函 数 名: hooks.c
*    功能说明: 二阶段 bootloader 早期钩子；在 bootloader_init() 之前关闭 ROM 打开的 flashboot 保护
*              看门狗（RWDT / MWDT0），并打印标记，用于定位启动卡点
*    形    参: V1.0
*    返 回 值: 无
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-25   --       建立文件；bootloader_before_init 关闭 flashboot 保护看门狗并打印标记
*********************************************************************************************************
*/
#include <stdbool.h>
#include <stdint.h>
#include "esp_rom_sys.h"
#include "hal/wdt_hal.h"

/*
*********************************************************************************************************
*    函 数 名: bootloader_hooks_include
*    功能说明: 强制链接器将本文件目标代码链接进 bootloader（钩子为弱符号，需引用本符号）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bootloader_hooks_include(void)
{
}

/*
*********************************************************************************************************
*    函 数 名: wdt_flashboot_disable
*    功能说明: 关闭指定看门狗的 flashboot 保护
*    形    参: hal : 看门狗 HAL 上下文
*    返 回 值: 无
*********************************************************************************************************
*/
static void wdt_flashboot_disable(wdt_hal_context_t *hal)
{
    wdt_hal_write_protect_disable(hal);
    wdt_hal_set_flashboot_en(hal, false);
    wdt_hal_write_protect_enable(hal);
}

/*
*********************************************************************************************************
*    函 数 名: bootloader_before_init
*    功能说明: 二阶段 bootloader 初始化前钩子；关闭 RWDT 与 MWDT0 的 flashboot 保护后打印标记
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bootloader_before_init(void)
{
    wdt_hal_context_t rwdt_ctx = RWDT_HAL_CONTEXT_DEFAULT();
    wdt_hal_context_t mwdt_ctx = {.inst = WDT_MWDT0, .mwdt_dev = &TIMERG0};

    wdt_flashboot_disable(&rwdt_ctx);
    wdt_flashboot_disable(&mwdt_ctx);

    esp_rom_printf("\r\n[BL_HOOK] before_init: flashboot WDT disabled\r\n");
}

/*********************************************** (END OF FILE) **********************************************/
