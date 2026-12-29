/*
*********************************************************************************************************
*    函 数 名: 告警检测接口声明
*    功能说明: alarm.h
*    形    参: V1.0
*    返 回 值: 告警检测接口声明（移植至 ESP32-P4 tasks 组件）
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-26   --       告警检测接口声明（移植至 ESP32-P4 tasks 组件）
*********************************************************************************************************
*/
#ifndef _ALARM_H_
#define _ALARM_H_



void alarm_task_function(void);
void alarm_elec_collection_param(void);			  
void alarm_net_collection_param(void);	 
void alarm_sensor_collection_param(void); 

uint8_t alarm_get_vlot_protec_status(void);
uint8_t alarm_get_current_protec_status(void);
uint8_t alarm_get_miu_protec_status(void);

#endif
/******************************************  (END OF FILE) **********************************************/
