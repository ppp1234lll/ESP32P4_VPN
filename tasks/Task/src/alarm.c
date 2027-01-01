/*
*********************************************************************************************************
*    函 数 名: 报警与保护处理
*    功能说明: alarm.c（本机只负责网线插拔与主网/摄像机网络状态告警；市电过欠压/过流、温湿度、
*              门/水浸/漏电等阈值保护均由控制板判断并通过 ERR 故障码上报）
*    形    参: V1.12
*    返 回 值: 网络状态告警判断接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.9    2026-11-23   zb/zh    直流断电阈值未写入时的兜底值改为 DCIN_VALID_MIN_V
*        V1.10   2026-12-26   --       移植 ESP32-P4：市电断电判据仅在市电计量/耦合功能开启时启用，
*                                      避免无计量芯片(电压为0)误报断电并触发反复软复位；去掉 lfs_unmount 段属性
*        V1.11   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                      app_biz.h/appconfig.h）
*        V1.12   2026-12-31   --       删除依赖本机未接入传感器的 alarm_elec_collection_param（本机计量芯片
*                                     市电断电判断）与 alarm_sensor_collection_param（本机 AHT20 温湿度告警），
*                                     移除对已删除的 det_get_collect_data/det_get_total_energy_handler/
*                                     det_get_inside_temp 接口引用；保留本机网络告警
*        V1.13   2026-12-31   --       删除从不被写入（恒返回 0）的保护状态结构 alarm_code_t 与
*                                     alarm_get_vlot/current/miu_protec_status 假 getter 链
*********************************************************************************************************
*/
#include "main.h"
#include "alarm.h"

/*
*********************************************************************************************************
*    函 数 名: alarm_task_function
*    功能说明: 告警任务主循环（10ms 周期，只做本机网络状态告警）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void alarm_task_function(void)
{
    for (;;) {
        alarm_net_collection_param();
        wdt_feed();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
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

/******************************************  (END OF FILE)  **********************************************/
