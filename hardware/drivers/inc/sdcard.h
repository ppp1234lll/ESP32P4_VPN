/*
*********************************************************************************************************
*    模块名称: SD 卡驱动模块
*    功能说明: ESP32-P4 SDMMC Slot 0，4 位总线，FAT 文件系统
*              CLK=GPIO43，CMD=GPIO44，DAT0~DAT3=GPIO39~42，CMD 和数据线外接 10k 上拉
*********************************************************************************************************
*/
#ifndef DRIVERS_SDCARD_H
#define DRIVERS_SDCARD_H

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_err.h"

#define SDCARD_PWRN_GPIO       GPIO_NUM_45     // Q12，低电平开启卡座 3.3V 电源
#define SDCARD_CD_GPIO         GPIO_NUM_46     // R55 上拉，插卡时接地
#define SDCARD_MOUNT_POINT     "/sdcard"

#define SDCARD_IO_LDO_CHANNEL  4               // VDDO_4 给 VDD_IO_5 供电，与 RS485 共用

/* 由同一任务管理挂载和卸载，挂载后使用 fopen/fread/fwrite/fclose 访问文件。 */
esp_err_t sdcard_init(void);          // 初始化并挂载，无卡返回 ESP_ERR_NOT_FOUND，插卡后可重试
bool sdcard_is_inserted(void);        // 初始化检测脚后读取卡座状态，低电平表示有卡
esp_err_t sdcard_deinit(void);        // 关闭所有文件后调用，卸载并关闭卡座电源
esp_err_t sdcard_test(void);          // 临时文件写入、回读校验及清理

/* 已挂载 SD 卡的只读摘要信息（供本地 Web“SD存储”页展示，不暴露 sdmmc 类型依赖） */
typedef struct
{
    uint16_t rca;               // 相对卡地址
    uint8_t  mfg_id;            // CID 厂商 ID (MID)
    uint32_t serial;            // CID 产品序列号 (PSN)
    char     name[9];           // CID 产品名（定长字符串）
    uint64_t capacity_bytes;    // 卡物理容量（字节）
    uint8_t  is_mmc;            // 1=MMC 卡，0=SD 卡
} sdcard_card_info_t;

bool sdcard_is_mounted(void);        // SD 卡当前是否已挂载（s_card 非空）
esp_err_t sdcard_get_card_info(sdcard_card_info_t *info); // 读取已挂载卡信息，未挂载返回 ESP_ERR_INVALID_STATE

#endif
/******************************************  (END OF FILE) **********************************************/
