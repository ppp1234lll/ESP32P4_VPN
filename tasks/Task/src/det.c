/*
*********************************************************************************************************
*    函 数 名: 数据采集与检测线程
*    功能说明: det.c（本机只维护复位按键与网络状态；控制板采集的电气量/温湿度/姿态/门/水浸等
*              一律由 ctrl_board 状态镜像提供，本文件不再设空壳采集函数或冗余副本缓存）
*    形    参: V1.11
*    返 回 值: 按键事件、摄像机/主网网络状态接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.6    2026-11-23   zb/zh    补 det_task_function 中 det_get_attitude_state_value() 漏写的分号
*        V1.7    2026-12-26   --       移植 ESP32-P4：按键改用 bsp_key(key_get_event)，GPS 已由 drivers 驱动，
*                                      移除 STM32 段属性/ADC 寄存器及未启用外设(AHT20/陀螺仪/门磁/计量芯片)依赖
*        V1.8   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*        V1.9   2026-12-31   --       configUSE_CTRL_BOARD=1 时同步控制板参数镜像到 sg_datacollec_t，
*                                     箱门/水浸状态改读控制板镜像
*        V1.10  2026-12-31   --       按 T113_TCP 口径移除控制板参数同步：本机不采集电压电流/温湿度等，
*                                     det 只维护本机按键与网络状态，控制板参数由上报层直读 ctrl_board 镜像
*        V1.11  2026-12-31   --       彻底清除本机未接入硬件的空壳接口：det_get_attitude_state_value、
*                                     det_get_temphumi_function、DC_IN/计量芯片/温湿度/姿态/门/水浸/漏电
*                                     等 getter 与缓存字段一并删除；复位按键事件收归本文件内部处理
*        V1.12  2026-12-31   --       det_main_network_and_camera_network 去掉对无实物继电器自愈计数器
*                                     app_set_net_reload_num 的调用，仅保留网络状态变化检测
*********************************************************************************************************
*/
#include "main.h"
#include "det.h"

#define RESET_KEY_INDEX     0U

/* 复位按键内部事件编码（仅本文件使用，避免与 bsp_key.h 的 KEY_NONE 重名冲突） */
#define DET_KEY_IDLE        0U
#define DET_KEY_RESET_EVT   1U
#define DET_KEY_RESET_ERASE 2U

data_collection_t sg_datacollec_t = {0};

/*
*********************************************************************************************************
*    函 数 名: det_key_reset_handle
*    功能说明: 处理复位按键事件（长按 3s 或连续 6 次短按恢复出厂参数）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void det_key_reset_handle(void)
{
    uint8_t val = sg_datacollec_t.key_s[RESET_KEY_INDEX];

    if (val == DET_KEY_RESET_EVT || val == DET_KEY_RESET_ERASE)
    {
        sg_datacollec_t.key_s[RESET_KEY_INDEX] = DET_KEY_IDLE;
        led_control_function(LD_GPRS, LD_ON);
        app_set_reset_function();
    }
}

/*
*********************************************************************************************************
*    函 数 名: det_task_function
*    功能说明: 检测任务主循环（仅处理本机复位按键事件，10ms 周期喂狗）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void det_task_function(void)
{
    while (1)
    {
        KEY_EVENT ev = key_get_event();

        if (ev == KEY_EVENT_LONG)
        {
            sg_datacollec_t.key_s[RESET_KEY_INDEX] = DET_KEY_RESET_EVT;
        }
        else if (ev == KEY_SIX_CLICK)
        {
            sg_datacollec_t.key_s[RESET_KEY_INDEX] = DET_KEY_RESET_ERASE;
        }
        det_key_reset_handle();
        wdt_feed();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/*
*********************************************************************************************************
*    函 数 名: det_main_network_and_camera_network
*    功能说明: 主网络与摄像机网络状态变化检查（返回是否变化；本机不驱动假继电器计数）
*    形    参: 无
*    返 回 值: 状态发生变化返回 1，否则 0
*********************************************************************************************************
*/
uint8_t det_main_network_and_camera_network(void)
{
    static uint8_t main_ip[2] = {0};
    static uint8_t camera[6] = {0};
    uint8_t changed = 0;

    for (uint8_t i = 0; i < 2; i++) {
        uint8_t cur = (i == 0) ? sg_datacollec_t.main_ip : sg_datacollec_t.main_sub_ip;
        if (main_ip[i] != cur) {
            changed = 1;
            main_ip[i] = cur;
        }
    }

    for (uint8_t i = 0; i < 6; i++) {
        uint8_t cur = sg_datacollec_t.camera[i];
        if (camera[i] != cur) {
            changed = 1;
            camera[i] = cur;
        }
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

/*
*********************************************************************************************************
*    函 数 名: det_get_camera_status
*    功能说明: 获取摄像机网络状态
*    形    参: num 摄像机序号(0~5)
*    返 回 值: NET_STATUS_E 状态值
*********************************************************************************************************
*/
uint8_t det_get_camera_status(uint8_t num)
{
    return (num < 6U) ? sg_datacollec_t.camera[num] : NET_STATUS_NO_IP;
}

/*
*********************************************************************************************************
*    函 数 名: det_set_main_network_status
*    功能说明: 设置主网络状态并同步故障码
*    形    参: status NET_STATUS_E 状态值
*    返 回 值: 无
*********************************************************************************************************
*/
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

/*
*********************************************************************************************************
*    函 数 名: det_get_main_network_status
*    功能说明: 获取主网络状态
*    形    参: 无
*    返 回 值: NET_STATUS_E 状态值
*********************************************************************************************************
*/
uint8_t det_get_main_network_status(void)
{
    return sg_datacollec_t.main_ip;
}

/*
*********************************************************************************************************
*    函 数 名: det_set_main_network_sub_status
*    功能说明: 设置主网络2状态并同步故障码
*    形    参: status NET_STATUS_E 状态值
*    返 回 值: 无
*********************************************************************************************************
*/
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

/*
*********************************************************************************************************
*    函 数 名: det_get_main_network_sub_status
*    功能说明: 获取主网络2状态
*    形    参: 无
*    返 回 值: NET_STATUS_E 状态值
*********************************************************************************************************
*/
uint8_t det_get_main_network_sub_status(void)
{
    return sg_datacollec_t.main_sub_ip;
}

/******************************************  (END OF FILE)  **********************************************/
