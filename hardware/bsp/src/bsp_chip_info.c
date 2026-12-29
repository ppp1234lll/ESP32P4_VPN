/*
*********************************************************************************************************
*    函 数 名: 芯片信息模块
*    功能说明: bsp_chip_info.c；中文打印芯片基础信息与固件配置信息
*    形    参: V1.0
*    返 回 值: 无
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；从 main.c 独立出芯片信息打印，新增 bsp_print_chip_info()
*        V1.1    2026-12-26   --       CHIP_ESP32S31 枚举加 #ifdef 保护；esp_psram_get_size 仅在 CONFIG_SPIRAM=1
*                                      时调用，兼容 ESP-IDF v6.0 且未启用 PSRAM 的工程配置
*********************************************************************************************************
*/
#include "bsp_chip_info.h"
#include <stdio.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_chip_info.h"
#include "esp_clk_tree.h"
#include "esp_flash.h"
#include "esp_psram.h"
#include "esp_app_desc.h"
#include "esp_mac.h"
#include "esp_system.h"

/*
*********************************************************************************************************
*    函 数 名: chip_model_name
*    功能说明: 芯片型号枚举转换为型号名称字符串
*    形    参: model : esp_chip_info_t 中读出的芯片型号枚举
*    返 回 值: 型号名称字符串；未收录的型号返回 "未知芯片"
*********************************************************************************************************
*/
static const char *chip_model_name(esp_chip_model_t model)
{
    switch (model)
    {
        case CHIP_ESP32:    return "ESP32";
        case CHIP_ESP32S2:  return "ESP32-S2";
        case CHIP_ESP32S3:  return "ESP32-S3";
        case CHIP_ESP32C2:  return "ESP32-C2";
        case CHIP_ESP32C3:  return "ESP32-C3";
        case CHIP_ESP32C5:  return "ESP32-C5";
        case CHIP_ESP32C6:  return "ESP32-C6";
        case CHIP_ESP32C61: return "ESP32-C61";
        case CHIP_ESP32H2:  return "ESP32-H2";
        case CHIP_ESP32H21: return "ESP32-H21";
        case CHIP_ESP32H4:  return "ESP32-H4";
        case CHIP_ESP32P4:  return "ESP32-P4";
#ifdef CHIP_ESP32S31
        case CHIP_ESP32S31: return "ESP32-S31";
#endif
        default:            return "未知芯片";
    }
}

/*
*********************************************************************************************************
*    函 数 名: reset_reason_name
*    功能说明: 复位原因枚举转换为中文说明
*    形    参: reason : esp_reset_reason() 返回的复位原因
*    返 回 值: 复位原因字符串
*********************************************************************************************************
*/
static const char *reset_reason_name(esp_reset_reason_t reason)
{
    switch (reason)
    {
        case ESP_RST_POWERON:    return "上电复位";
        case ESP_RST_EXT:        return "外部引脚复位";
        case ESP_RST_SW:         return "软件复位";
        case ESP_RST_PANIC:      return "异常复位";
        case ESP_RST_INT_WDT:    return "中断看门狗复位";
        case ESP_RST_TASK_WDT:   return "任务看门狗复位";
        case ESP_RST_WDT:        return "其他看门狗复位";
        case ESP_RST_DEEPSLEEP:  return "深睡唤醒";
        case ESP_RST_BROWNOUT:   return "欠压复位";
        case ESP_RST_SDIO:       return "SDIO 复位";
        case ESP_RST_USB:        return "USB 复位";
        case ESP_RST_JTAG:       return "JTAG 复位";
        case ESP_RST_EFUSE:      return "eFuse 错误复位";
        case ESP_RST_PWR_GLITCH: return "电源毛刺复位";
        case ESP_RST_CPU_LOCKUP: return "CPU 死锁复位";
        default:                 return "未知原因";
    }
}

/*
*********************************************************************************************************
*    函 数 名: bsp_print_chip_info
*    功能说明: 打印芯片基础信息（型号、版本、核心数、主频、特性、Flash/PSRAM 容量、MAC）
*              与固件配置信息（IDF 版本、工程名、固件版本、编译时间、复位原因、空闲内存）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void bsp_print_chip_info(void)
{
    esp_chip_info_t chip_info;
    const esp_app_desc_t *app_desc;
    uint32_t flash_size = 0;
    uint32_t cpu_freq_hz = 0;
    size_t psram_size = 0;
    uint8_t mac[6] = {0};
    uint32_t features;

    esp_chip_info(&chip_info);
    features = chip_info.features;

    printf("\r\n==================== 芯片信息 ====================\r\n");
    printf("芯片型号 : %s\r\n", chip_model_name(chip_info.model));
    printf("芯片版本 : v%u.%u\r\n", (unsigned)(chip_info.revision / 100), (unsigned)(chip_info.revision % 100));
    printf("CPU 核心 : %u 核\r\n", (unsigned)chip_info.cores);

    /* 主频优先读取时钟树实际值，失败时退回 sdkconfig 配置值 */
    if (esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &cpu_freq_hz) == ESP_OK)
    {
        printf("CPU 主频 : %u MHz\r\n", (unsigned)(cpu_freq_hz / 1000000));
    }
    else
    {
        printf("CPU 主频 : %d MHz\r\n", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    }

    printf("芯片特性 : ");
    if (features == 0)
    {
        printf("无");
    }
    else
    {
        if (features & CHIP_FEATURE_EMB_FLASH)  printf("内嵌 Flash ");
        if (features & CHIP_FEATURE_EMB_PSRAM)  printf("内嵌 PSRAM ");
        if (features & CHIP_FEATURE_WIFI_BGN)   printf("2.4GHz Wi-Fi ");
        if (features & CHIP_FEATURE_BT)         printf("蓝牙经典 ");
        if (features & CHIP_FEATURE_BLE)        printf("蓝牙 BLE ");
        if (features & CHIP_FEATURE_IEEE802154) printf("IEEE 802.15.4 ");
    }
    printf("\r\n");

    if (esp_flash_get_size(NULL, &flash_size) == ESP_OK)
    {
        printf("Flash 容量 : %u MB\r\n", (unsigned)(flash_size / (1024 * 1024)));
    }
    else
    {
        printf("Flash 容量 : 读取失败\r\n");
    }

#if CONFIG_SPIRAM
    psram_size = esp_psram_get_size();
#else
    psram_size = 0;
#endif
    if (psram_size > 0)
    {
        printf("PSRAM 容量 : %u MB\r\n", (unsigned)(psram_size / (1024 * 1024)));
    }
    else
    {
        printf("PSRAM 容量 : 未检测到\r\n");
    }

    if (esp_efuse_mac_get_default(mac) == ESP_OK)
    {
        printf("芯片 MAC : %02X:%02X:%02X:%02X:%02X:%02X\r\n",
               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }

    app_desc = esp_app_get_description();
    printf("==================== 固件配置 ====================\r\n");
    printf("IDF 版本 : %s\r\n", esp_get_idf_version());
    printf("工程名称 : %s\r\n", app_desc->project_name);
    printf("固件版本 : %s\r\n", app_desc->version);
    printf("编译时间 : %s %s\r\n", app_desc->date, app_desc->time);
    printf("复位原因 : %s\r\n", reset_reason_name(esp_reset_reason()));
    printf("空闲内存 : %u KB\r\n", (unsigned)(esp_get_free_heap_size() / 1024));
    printf("==================================================\r\n\r\n");
}
/******************************************  (END OF FILE) **********************************************/
