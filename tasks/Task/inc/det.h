/*
*********************************************************************************************************
*    函 数 名: 采集检测数据缓存与查询接口声明
*    功能说明: det.h（仅声明本机主控板自身具备的状态：复位按键、网络状态与用电量掉电保存缓存；
*              电气量/温湿度/姿态/门/水浸/继电器等传感器均由控制板采集，走 ctrl_board 镜像）
*    形    参: V1.1
*    返 回 值: 采集检测数据缓存与查询接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-26   --       采集检测数据缓存与查询接口声明
*        V1.1    2026-12-31   --       删除本机未接入硬件的空壳检测/电量接口与对应缓存字段（AHT20 温湿度、
*                                     陀螺仪姿态、门磁、水浸、漏电、计量芯片、DC_IN），保留本机按键、
*                                     网络状态与重启保存用电量缓存（electricity_*）
*********************************************************************************************************
*/
#ifndef _DET_H_
#define _DET_H_

#ifndef RELAY_NUM
#define RELAY_NUM 6
#endif
#ifndef KEYS_COUNT
#define KEYS_COUNT 8
#endif

/* 网络状态编码(主网、主网2、摄像机通用) */
typedef enum
{
    NET_STATUS_NO_IP  = 0,   // 无IP
    NET_STATUS_NORMAL = 1,   // 网络正常
    NET_STATUS_FAULT  = 2,   // 网络故障
    NET_STATUS_DELAY  = 4,   // 网络延时
    NET_STATUS_LOSS   = 5,   // 丢包
}NET_STATUS_E;

/* 用电量（仅作重启/NVS 存储载体，当前不由本机计量芯片累加） */
typedef struct {
    float total; // 总用电量
    float port[RELAY_NUM];
} electricity_t;

typedef struct
{
    uint8_t key_s[KEYS_COUNT];       // 按键事件缓存（bit0：复位按键事件）

    uint8_t camera[6];               // 摄像机网络状态：0-无IP 1-正常 2-故障 4-延时 5-丢包
    uint8_t main_ip;                 // 主网络状态：   0-无IP 1-正常 2-故障 4-延时 5-丢包
    uint8_t main_sub_ip;             // 主网络2状态：  0-无IP 1-正常 2-故障 4-延时 5-丢包

    electricity_t electricity_current; // 当前用电量（重启前保存 NVS 用）
    electricity_t electricity_all;     // 总用电量（开机读取 NVS 用）
} data_collection_t;

extern data_collection_t sg_datacollec_t;

/* 供外部调用 */
void det_task_function(void);

uint8_t det_main_network_and_camera_network(void);

void det_set_camera_status(uint8_t num,uint8_t status);     // 设置摄像机状态
uint8_t det_get_camera_status(uint8_t num);                 // 获取摄像机状态
void det_set_main_network_status(uint8_t status);           // 设置主网络状态
uint8_t det_get_main_network_status(void);                  // 获取主网络状态
void det_set_main_network_sub_status(uint8_t status);       // 设置主网络状态 - 2
uint8_t det_get_main_network_sub_status(void);              // 获取主网络状态 - 2

#endif
/******************************************  (END OF FILE) **********************************************/
