/*
*********************************************************************************************************
*    函 数 名: 报警与保护处理
*    功能说明: alarm.c
*    形    参: V1.10
*    返 回 值: 电压/电流/漏电/网络与传感器告警判断接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.9    2026-11-23   zb/zh    直流断电阈值未写入时的兜底值改为 DCIN_VALID_MIN_V
*        V1.10   2026-12-26   --       移植 ESP32-P4：市电断电判据仅在市电计量/耦合功能开启时启用，
*                                      避免无计量芯片(电压为0)误报断电并触发反复软复位；去掉 lfs_unmount 段属性
*        V1.11   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                      app_biz.h/appconfig.h）
*********************************************************************************************************
*/
#include "main.h"
#include "alarm.h"

#define ALARM_LOW_VOLTAGE       50
#define ALARM_AC_STARTUP_CNT    300U

typedef struct
{
    uint8_t current;
    uint8_t volt;
    uint8_t miu;
    uint8_t dc_off;
    uint8_t dc_over;
    uint8_t dc_under;
    uint8_t mcb;
} alarm_code_t;

static alarm_code_t sg_alarm_code_t = {0};
static struct threshold_params *sg_alarm_threshold_t = NULL;
static data_collection_t *sg_alarm_data_t = NULL;

/*
*********************************************************************************************************
*    函 数 名: alarm_task_function
*    功能说明: 告警任务主循环（10ms 周期）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void alarm_task_function(void)
{
    sg_alarm_threshold_t = (struct threshold_params *)app_get_threshold_param_function();
    sg_alarm_data_t = (data_collection_t *)det_get_collect_data();
    for (;;) {
        alarm_elec_collection_param();
        alarm_net_collection_param();
        alarm_sensor_collection_param();
        wdt_feed();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/*
*********************************************************************************************************
*    函 数 名: alarm_elec_collection_param
*    功能说明: 市电/直流断电判断（仅在对应硬件功能开启时参与判断）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void alarm_elec_collection_param(void)
{
#if (configUSE_AC220V_VOLT == 1 || configUSE_AC220V_COUPLING == 1)
    static uint32_t elec_error = 0;
    static uint32_t elec_normal = 0;
    static uint16_t ac_startup_cnt = 0;
    uint8_t ac_present;

    if (ac_startup_cnt < ALARM_AC_STARTUP_CNT) {
        ac_startup_cnt++;
        ac_present = 1;
    } else {
        ac_present = (det_get_total_energy_handler(ENERGY_VOLTAGE) >= ALARM_LOW_VOLTAGE) ? 1 : 0;
    }

    if (ac_present == 0) {
        if ((elec_error & 0x01) == 0) {
            elec_error |= 0x01;
            elec_normal &= ~0x01U;
            app_power_fail_protection_function();
            Error_Set(ELEC_MAIN_AC);
            app_report_information_immediately(1);
        }
    } else {
        if ((elec_normal & 0x01) == 0) {
            uint8_t ac_recover = ((elec_error & 0x01) != 0) ? 1 : 0;
            elec_normal |= 0x01;
            elec_error &= ~0x01U;
            Error_Clear(ELEC_MAIN_AC);
            app_report_information_immediately(0);
            app_power_open_protection_function();
            if (ac_recover != 0) {
                vTaskDelay(pdMS_TO_TICKS(100));
                app_system_softreset();
            }
        }
    }
#else
    /* P4 当前配置未启用市电计量与耦合检测：保持市电正常，不清空其他故障码 */
    if (sg_alarm_threshold_t == NULL || sg_alarm_data_t == NULL) {
        return;
    }
#endif
}

/*
*********************************************************************************************************
*    函 数 名: alarm_net_collection_param
*    功能说明: 网口状态与主网/摄像机网络变化告警判断
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void alarm_net_collection_param(void)
{
    static uint32_t net_error = 0;
    static uint32_t net_normal = 0;

    if (eth_get_network_cable_status() == 0) {
        if ((net_error & 0x01) == 0) {
            net_error |= 0x01;
            net_normal &= ~0x01U;
            Error_Set(NET_LAN_PORT);
            app_report_information_immediately(1);
        }
    } else {
        if ((net_normal & 0x01) == 0) {
            net_normal |= 0x01;
            net_error &= ~0x01U;
            Error_Clear(NET_LAN_PORT);
            app_report_information_immediately(0);
        }
    }

    if (det_main_network_and_camera_network() == 1U) {
        app_report_information_immediately(1);
    }
}

/*
*********************************************************************************************************
*    函 数 名: alarm_sensor_collection_param
*    功能说明: 温湿度/门磁/水浸/倾斜传感器告警判断（未启用硬件时不动作）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void alarm_sensor_collection_param(void)
{
#if (configUSE_AHT20 == 1)
    float temp = det_get_inside_temp();
    float humi = det_get_inside_humi();
    if (temp > sg_alarm_threshold_t->temp_high) Error_Set(SENSOR_TEMP_HIGH);
    else Error_Clear(SENSOR_TEMP_HIGH);
    if (temp < sg_alarm_threshold_t->temp_low) Error_Set(SENSOR_TEMP_LOW);
    else Error_Clear(SENSOR_TEMP_LOW);
    if (humi > sg_alarm_threshold_t->humi_high) Error_Set(SENSOR_HUMI_HIGH);
    else Error_Clear(SENSOR_HUMI_HIGH);
#endif
}

/*******************************************************************************************************
*    函 数 名: alarm_get_vlot_protec_status
*    功能说明: alarm_get_vlot_protec_status（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t alarm_get_vlot_protec_status(void)
{
    return sg_alarm_code_t.volt;
}

/*******************************************************************************************************
*    函 数 名: alarm_get_current_protec_status
*    功能说明: alarm_get_current_protec_status（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t alarm_get_current_protec_status(void)
{
    return sg_alarm_code_t.current;
}

/*******************************************************************************************************
*    函 数 名: alarm_get_miu_protec_status
*    功能说明: alarm_get_miu_protec_status（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t alarm_get_miu_protec_status(void)
{
    return sg_alarm_code_t.miu;
}

/******************************************  (END OF FILE) **********************************************/
