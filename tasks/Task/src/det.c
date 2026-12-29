/*
*********************************************************************************************************
*    函 数 名: 数据采集与检测线程
*    功能说明: det.c
*    形    参: V1.7
*    返 回 值: 按键事件、摄像机/主网网络状态、电量参数与传感器数据接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.6    2026-11-23   zb/zh    补 det_task_function 中 det_get_attitude_state_value() 漏写的分号
*        V1.7    2026-12-26   --       移植 ESP32-P4：按键改用 bsp_key(key_get_event)，GPS 已由 drivers 驱动，
*                                      移除 STM32 段属性/ADC 寄存器及未启用外设(AHT20/陀螺仪/门磁/计量芯片)依赖
*        V1.8   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*********************************************************************************************************
*/
#include "main.h"
#include "det.h"

#define RESET_KEY_INDEX     0U
#define DET_KEY_EVT_CNT     8U

data_collection_t sg_datacollec_t = {0};

/*
*********************************************************************************************************
*    函 数 名: det_task_function
*    功能说明: 检测任务主循环（按键事件、网络状态轮询）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_task_function(void)
{
    while (1) {
        KEY_EVENT ev = key_get_event();
        if (ev == KEY_EVENT_LONG) {
            det_set_key_value(RESET_KEY_INDEX, KEY_EVNT);
        } else if (ev == KEY_SIX_CLICK) {
            det_set_key_value(RESET_KEY_INDEX, KEY_ERASE);
        }
        det_get_key_status_function();
        det_get_attitude_state_value();
        det_get_temphumi_function();
        wdt_feed();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/*
*********************************************************************************************************
*    函 数 名: det_get_key_status_function
*    功能说明: 处理复位按键事件（长按 3s 或连续 6 次短按恢复出厂参数）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_get_key_status_function(void)
{
    uint8_t val = sg_datacollec_t.key_s[RESET_KEY_INDEX];
    if (val == KEY_EVNT || val == KEY_ERASE) {
        det_set_key_value(RESET_KEY_INDEX, KEY_NONE);
        led_control_function(LD_GPRS, LD_ON);
        app_set_reset_function();
    }
}

/*
*********************************************************************************************************
*    函 数 名: det_get_dc_in_voltage_function
*    功能说明: 计算直流输入电压（未启用 DC_IN 硬件时保持 0）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_get_dc_in_voltage_function(void)
{
    sg_datacollec_t.dcin_voltage = 0.0f;
}

/*
*********************************************************************************************************
*    函 数 名: det_main_network_and_camera_network
*    功能说明: 主网络与摄像机网络状态变化检查，触发网络自愈计数
*    形    参: 无
*    返 回 值: 状态发生变化返回 1，否则 0
*********************************************************************************************************
*/
uint8_t det_main_network_and_camera_network(void)
{
    static uint8_t main_ip[2] = {0};
    static uint8_t camera[6] = {0};
    uint8_t changed = 0;
    uint8_t reload_main = 0;
    uint8_t reload_carema = 0;

    for (uint8_t i = 0; i < 2; i++) {
        uint8_t cur = (i == 0) ? sg_datacollec_t.main_ip : sg_datacollec_t.main_sub_ip;
        if (main_ip[i] != cur) {
            changed = 1;
            if (main_ip[i] == NET_STATUS_NORMAL && cur == NET_STATUS_FAULT) {
                reload_main = 1;
            }
            main_ip[i] = cur;
        }
    }

    for (uint8_t i = 0; i < 6; i++) {
        uint8_t cur = sg_datacollec_t.camera[i];
        if (camera[i] != cur) {
            changed = 1;
            if (camera[i] == NET_STATUS_NORMAL && cur == NET_STATUS_FAULT) {
                reload_carema = 1;
            }
            camera[i] = cur;
        }
    }

    if (reload_main) {
        app_set_net_reload_num(RELAY_1);
    }
    if (reload_carema) {
        app_set_net_reload_num(RELAY_2);
        app_set_net_reload_num(RELAY_3);
    }
    return changed;
}

/*
*********************************************************************************************************
*    函 数 名: det_set_camera_status
*    功能说明: 设置摄像机网络状态并同步故障码
*    形    参: num 摄像机序号(0~5), status NET_STATUS_E 状态值
*    返 回 值: 无
*********************************************************************************************************
*/
void det_set_camera_status(uint8_t num, uint8_t status)
{
    if (num >= 6U) {
        return;
    }
    sg_datacollec_t.camera[num] = status;

    uint32_t code_fault = NET_CAREMA1_FAULT + ((uint32_t)num << 16);
    uint32_t code_delay = NET_CAREMA1_DELAY + ((uint32_t)num << 16);
    uint32_t code_loss  = NET_CAREMA1_LOSS  + ((uint32_t)num << 16);

    switch (status) {
        case NET_STATUS_FAULT: Error_Set(code_fault); break;
        case NET_STATUS_DELAY: Error_Set(code_delay); break;
        case NET_STATUS_LOSS:  break;
        default:
            Error_Clear(code_fault);
            Error_Clear(code_delay);
            Error_Clear(code_loss);
            break;
    }
}

/*******************************************************************************************************
*    函 数 名: det_get_camera_status
*    功能说明: det_get_camera_status（业务接口实现）
*    形    参: num
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t det_get_camera_status(uint8_t num)
{
    return (num < 6U) ? sg_datacollec_t.camera[num] : NET_STATUS_NO_IP;
}

/*******************************************************************************************************
*    函 数 名: det_set_main_network_status
*    功能说明: det_set_main_network_status（业务接口实现）
*    形    参: status
*    返 回 值: void
*******************************************************************************************************/
void det_set_main_network_status(uint8_t status)
{
    sg_datacollec_t.main_ip = status;
    switch (status) {
        case NET_STATUS_FAULT: Error_Set(NET_MAIN_FAULT); break;
        case NET_STATUS_DELAY: Error_Set(NET_MAIN_DELAY); break;
        case NET_STATUS_LOSS:  break;
        default:
            Error_Clear(NET_MAIN_FAULT);
            Error_Clear(NET_MAIN_DELAY);
            Error_Clear(NET_MAIN_LOSS);
            Error_Clear(NET_MAIN_IP_UNCONFIG);
            break;
    }
}

/*******************************************************************************************************
*    函 数 名: det_get_main_network_status
*    功能说明: det_get_main_network_status（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t det_get_main_network_status(void)
{
    return sg_datacollec_t.main_ip;
}

/*******************************************************************************************************
*    函 数 名: det_set_main_network_sub_status
*    功能说明: det_set_main_network_sub_status（业务接口实现）
*    形    参: status
*    返 回 值: void
*******************************************************************************************************/
void det_set_main_network_sub_status(uint8_t status)
{
    sg_datacollec_t.main_sub_ip = status;
    switch (status) {
        case NET_STATUS_FAULT: Error_Set(NET_MAIN2_FAULT); break;
        case NET_STATUS_DELAY: Error_Set(NET_MAIN2_DELAY); break;
        case NET_STATUS_LOSS:  break;
        default:
            Error_Clear(NET_MAIN2_FAULT);
            Error_Clear(NET_MAIN2_DELAY);
            Error_Clear(NET_MAIN2_LOSS);
            Error_Clear(NET_MAIN2_IP_UNCONFIG);
            break;
    }
}

/*******************************************************************************************************
*    函 数 名: det_get_main_network_sub_status
*    功能说明: det_get_main_network_sub_status（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t det_get_main_network_sub_status(void)
{
    return sg_datacollec_t.main_sub_ip;
}

/*******************************************************************************************************
*    函 数 名: det_set_total_energy_bl0910
*    功能说明: det_set_total_energy_bl0910（业务接口实现）
*    形    参: num、data
*    返 回 值: void
*******************************************************************************************************/
void det_set_total_energy_bl0910(uint8_t num, uint32_t data) { (void)num; (void)data; }
/*******************************************************************************************************
*    函 数 名: det_set_total_energy_bl0906
*    功能说明: det_set_total_energy_bl0906（业务接口实现）
*    形    参: num、data
*    返 回 值: void
*******************************************************************************************************/
void det_set_total_energy_bl0906(uint8_t num, float data)    { (void)num; (void)data; }
/*******************************************************************************************************
*    函 数 名: det_set_total_energy_bl0942
*    功能说明: det_set_total_energy_bl0942（业务接口实现）
*    形    参: num、data
*    返 回 值: void
*******************************************************************************************************/
void det_set_total_energy_bl0942(uint8_t num, float data)    { (void)num; (void)data; }
/*******************************************************************************************************
*    函 数 名: det_set_total_energy_bl0939
*    功能说明: det_set_total_energy_bl0939（业务接口实现）
*    形    参: num、data
*    返 回 值: void
*******************************************************************************************************/
void det_set_total_energy_bl0939(uint8_t num, float data)    { (void)num; (void)data; }
/*******************************************************************************************************
*    函 数 名: det_set_total_energy_bl0972
*    功能说明: det_set_total_energy_bl0972（业务接口实现）
*    形    参: num、data
*    返 回 值: void
*******************************************************************************************************/
void det_set_total_energy_bl0972(uint8_t num, float data)    { (void)num; (void)data; }

void *det_get_collect_data(void)
{
    return &sg_datacollec_t;
}

/*******************************************************************************************************
*    函 数 名: det_get_total_energy_handler
*    功能说明: det_get_total_energy_handler（业务接口实现）
*    形    参: num
*    返 回 值: float
*******************************************************************************************************/
float det_get_total_energy_handler(uint8_t num)
{
    switch (num) {
        case ENERGY_VOLTAGE: return sg_datacollec_t.total_energy.voltage;
        case ENERGY_CURRENT: return sg_datacollec_t.total_energy.current;
        case ENERGY_POWER:   return sg_datacollec_t.total_energy.power;
        case ENERGY_ENERGY:  return sg_datacollec_t.electricity_current.total;
        default:             return 0.0f;
    }
}

/*******************************************************************************************************
*    函 数 名: det_get_output_energy_handler
*    功能说明: det_get_output_energy_handler（业务接口实现）
*    形    参: channel、num
*    返 回 值: float
*******************************************************************************************************/
float det_get_output_energy_handler(uint8_t channel, uint8_t num)
{
    if (channel >= RELAY_NUM) {
        return 0.0f;
    }
    switch (num) {
        case ENERGY_VOLTAGE: return sg_datacollec_t.total_energy.voltage;
        case ENERGY_CURRENT: return sg_datacollec_t.acport_energy[channel].current;
        case ENERGY_POWER:   return sg_datacollec_t.acport_energy[channel].power;
        case ENERGY_ENERGY:  return sg_datacollec_t.electricity_current.port[channel];
        default:             return 0.0f;
    }
}

/*******************************************************************************************************
*    函 数 名: det_get_temphumi_function
*    功能说明: det_get_temphumi_function（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void det_get_temphumi_function(void)
{
    /* P4 未配置 AHT20 */
}

/*******************************************************************************************************
*    函 数 名: det_get_inside_temp
*    功能说明: det_get_inside_temp（业务接口实现）
*    形    参: 无
*    返 回 值: float
*******************************************************************************************************/
float det_get_inside_temp(void)
{
    return sg_datacollec_t.temp_inside;
}

/*******************************************************************************************************
*    函 数 名: det_get_inside_humi
*    功能说明: det_get_inside_humi（业务接口实现）
*    形    参: 无
*    返 回 值: float
*******************************************************************************************************/
float det_get_inside_humi(void)
{
    return sg_datacollec_t.humi_inside;
}

/*******************************************************************************************************
*    函 数 名: det_set_key_value
*    功能说明: det_set_key_value（业务接口实现）
*    形    参: key_id、key_value
*    返 回 值: void
*******************************************************************************************************/
void det_set_key_value(uint8_t key_id, uint8_t key_value)
{
    if (key_id < DET_KEY_EVT_CNT) {
        sg_datacollec_t.key_s[key_id] = key_value;
    }
}

/*******************************************************************************************************
*    函 数 名: det_get_key_value
*    功能说明: det_get_key_value（业务接口实现）
*    形    参: key_id
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t det_get_key_value(uint8_t key_id)
{
    return (key_id < DET_KEY_EVT_CNT) ? sg_datacollec_t.key_s[key_id] : KEY_NONE;
}

/*******************************************************************************************************
*    函 数 名: det_get_miu_value
*    功能说明: det_get_miu_value（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t det_get_miu_value(void)
{
    return sg_datacollec_t.residual_c;
}

/*******************************************************************************************************
*    函 数 名: det_get_attitude_state_value
*    功能说明: det_get_attitude_state_value（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void det_get_attitude_state_value(void)
{
    /* P4 未配置陀螺仪 */
}

/*******************************************************************************************************
*    函 数 名: det_get_cabinet_posture
*    功能说明: det_get_cabinet_posture（业务接口实现）
*    形    参: 无
*    返 回 值: uint16_t
*******************************************************************************************************/
uint16_t det_get_cabinet_posture(void)
{
    return sg_datacollec_t.attitude_acc;
}

/*******************************************************************************************************
*    函 数 名: det_get_cabinet_door_status
*    功能说明: det_get_cabinet_door_status（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t det_get_cabinet_door_status(void)
{
    return 0;
}

/*******************************************************************************************************
*    函 数 名: det_get_water_status
*    功能说明: det_get_water_status（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t det_get_water_status(void)
{
    return 0;
}

/******************************************  (END OF FILE) **********************************************/
