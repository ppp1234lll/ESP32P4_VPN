/*
*********************************************************************************************************
*    模块名称: 业务兼容层实现
*    修改记录 :
*        V1.0    2026-12-26   --       新增硬件/协议兼容层：RTC、SNMP、ONVIF、能量统计、看门狗喂狗适配
*        V1.1   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*        V1.2   2026-12-28   --       onvif_get_ipc_param、snmp_* 与 OID BER 编码迁移至 LWIP/onvif、
*                                     LWIP/snmp_udp 模块，本文件只保留 GPS/RTC/MAC/Flash/能量等兼容函数
*********************************************************************************************************
*/
#include "main.h"
#include "esp_eth.h"

static atgm336h_data_t s_gnss;
atgm336h_data_t *atgm336h_get_gnss_data(void)
{
    GPS_Data gd = {0};
    gps_get_data(&gd);
    memset(&s_gnss, 0, sizeof(s_gnss));
    s_gnss.latitude = gd.latitude;
    s_gnss.longitude = gd.longitude;
    s_gnss.lat_dir = (gd.latitude >= 0) ? 'N' : 'S';
    s_gnss.lon_dir = (gd.longitude >= 0) ? 'E' : 'W';
    s_gnss.fix_quality = gd.quality;
    s_gnss.fix_status = gd.valid;
    s_gnss.num_satellites = gd.satellites;
    s_gnss.hdop = gd.hdop;
    s_gnss.altitude = gd.altitude;
    s_gnss.is_valid = gd.valid;
    s_gnss.status = gd.valid;
    return &s_gnss;
}

/*******************************************************************************************************
*    函 数 名: bsp_WriteCpuFlash_Save
*    功能说明: bsp_WriteCpuFlash_Save（业务接口实现）
*    形    参: store、addr、data、len
*    返 回 值: int
*******************************************************************************************************/
int bsp_WriteCpuFlash_Save(uint32_t store, uint32_t addr, uint8_t *data, uint32_t len)
{
    (void)store; (void)addr; (void)data; (void)len;
    return 0;
}

/*******************************************************************************************************
*    函 数 名: bsp_ReadCpuFlash
*    功能说明: bsp_ReadCpuFlash（业务接口实现）
*    形    参: addr、data、len
*    返 回 值: void
*******************************************************************************************************/
void bsp_ReadCpuFlash(uint32_t addr, uint8_t *data, uint32_t len)
{
    (void)addr;
    if (data != NULL && len > 0) memset(data, 0xFF, len);
}

/*******************************************************************************************************
*    函 数 名: TimeBySecond
*    功能说明: TimeBySecond（业务接口实现）
*    形    参: second
*    返 回 值: void
*******************************************************************************************************/
void TimeBySecond(uint32_t second)
{
    if (second == 0) return;
    time_t t = (time_t)second + 8 * 3600;
    struct tm tmv;
    if (gmtime_r(&t, &tmv) == NULL) return;
    RTC_Time r = {
        .year = tmv.tm_year + 1900,
        .month = tmv.tm_mon + 1,
        .day = tmv.tm_mday,
        .hour = tmv.tm_hour,
        .minute = tmv.tm_min,
        .second = tmv.tm_sec,
        .weekday = tmv.tm_wday,
    };
    rtc_set_time(&r);
}

uint8_t *lwip_get_mac_addr(void)
{
    static uint8_t s_mac_str[24];
    static bool s_done = false;
    if (!s_done) {
        uint8_t mac[6] = {0};
        void *eth_handle = ethernet_get_eth_handle();
        if (eth_handle != NULL && esp_eth_ioctl(eth_handle, ETH_CMD_G_MAC_ADDR, mac) == ESP_OK) {
            /* ok */
        } else {
            (void)esp_read_mac(mac, ESP_MAC_ETH);
        }
        snprintf((char *)s_mac_str, sizeof(s_mac_str), "%02x-%02x-%02x-%02x-%02x-%02x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        s_done = true;
    }
    return s_mac_str;
}

/* 继电器状态占位：本板无参考继电器驱动，默认全为 0（断开），索引越界返回 0 */
uint8_t relay_get_status(RELAY_DEV dev)
{
    static const uint8_t s_relay_off[RELAY_NUM] = {0};
    uint8_t idx = (uint8_t)dev;
    return (idx < RELAY_NUM) ? s_relay_off[idx] : 0U;
}

/* 与参考 httpd_ssi.c 一致的格式化：整数.两位小数 */
void Get_Total_Energy_Handler(char *buf, uint8_t num)
{
    if (buf == NULL) return;
    float temp = det_get_total_energy_handler(num);
    uint32_t ip = (uint32_t)temp;
    uint32_t fp = (uint32_t)((temp - (float)ip) * 100.0f);
    snprintf(buf, 24, "%lu.%02lu", (unsigned long)ip, (unsigned long)(fp % 100U));
}

/*******************************************************************************************************
*    函 数 名: Get_Output_Energy_Handler
*    功能说明: Get_Output_Energy_Handler（业务接口实现）
*    形    参: buf、channel、num
*    返 回 值: void
*******************************************************************************************************/
void Get_Output_Energy_Handler(char *buf, uint8_t channel, uint8_t num)
{
    if (buf == NULL) return;
    float temp = det_get_output_energy_handler(channel, num);
    uint32_t ip = (uint32_t)temp;
    uint32_t fp = (uint32_t)((temp - (float)ip) * 100.0f);
    snprintf(buf, 24, "%lu.%02lu", (unsigned long)ip, (unsigned long)(fp % 100U));
}

/*******************************************************************************************************
*    函 数 名: FeedFwdgt
*    功能说明: FeedFwdgt（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void FeedFwdgt(void)
{
    wdt_feed();
}
/******************************************  (END OF FILE) **********************************************/
