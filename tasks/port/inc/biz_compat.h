/*
*********************************************************************************************************
*    模块名称: 业务兼容层（GPS、Flash 占位接口、OTA 直写钩子、时间转换；IPC/SNMP 类型引自 LWIP）
*    修改记录 :
*        V1.0    2026-12-26   --       新增业务兼容层头文件（RTC/SNMP/ONVIF/能量统计/喂狗等接口）
*********************************************************************************************************
*/
#ifndef BIZ_COMPAT_H
#define BIZ_COMPAT_H

#include <stdint.h>
#include "app.h"

/* ATGM336H 兼容结构（由本工程 GPS_Data 适配） */
typedef struct
{
    double latitude;
    double longitude;
    char lat_dir;
    char lon_dir;
    uint8_t fix_quality;
    uint8_t fix_status;
    uint8_t num_satellites;
    double hdop;
    double altitude;
    uint16_t dgps_id;
    uint8_t is_valid;
    uint8_t status;
} atgm336h_data_t;

atgm336h_data_t *atgm336h_get_gnss_data(void);

/* ONVIF 与 SNMP 类型/接口已迁移至 LWIP/onvif/onvif.h 与 LWIP/snmp_udp/snmp_udp.h */
#include "onvif.h"
#include "snmp_udp.h"

/* Flash 读写占位（参数持久化统一走 NVS save.c，此处返回成功保证旧调用点链接通过） */
int bsp_WriteCpuFlash_Save(uint32_t store, uint32_t addr, uint8_t *data, uint32_t len);
void bsp_ReadCpuFlash(uint32_t addr, uint8_t *data, uint32_t len);

/* 平台对时辅助：second 为 UTC 秒数，转换本地时间后写入 RTC */
void TimeBySecond(uint32_t second);

/* 有线 MAC 字符串（"xx-xx-xx-xx-xx-xx"） */
uint8_t *lwip_get_mac_addr(void);

/* OTA 直写分区钩子（由 update.c 实现，供 update_http.c 调用） */
int  ota_port_write_chunk(const uint8_t *data, uint32_t section_index, uint32_t section_len);
void ota_port_abort(void);
void ota_port_finish_and_reboot(uint16_t section_total, uint16_t section_len) __attribute__((noreturn));

/* 继电器占位（本板未接参考板继电器芯片，仅维护软件状态供协议上报） */
typedef enum
{
    RELAY_1 = 0,
    RELAY_2,
    RELAY_3,
    RELAY_4,
    RELAY_5,
    RELAY_6
} RELAY_DEV;

uint8_t relay_get_status(RELAY_DEV dev);
void Get_Total_Energy_Handler(char *buf, uint8_t num);
void Get_Output_Energy_Handler(char *buf, uint8_t channel, uint8_t num);
void FeedFwdgt(void);

#endif /* BIZ_COMPAT_H */
/******************************************  (END OF FILE) **********************************************/
