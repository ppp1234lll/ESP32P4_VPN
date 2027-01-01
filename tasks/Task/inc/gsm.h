/*
*********************************************************************************************************
*    函 数 名: 4G无线通信接口(AT/ECM 双方案)
*    功能说明: gsm.h
*    形    参: V1.0
*    返 回 值: 声明 4G 业务链路对外接口；ECM 模式下重定向到 ecm_comm_*
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    新增 configUSE_ECM_COMM 下的 gsm_* -> ecm_comm_* 接口重定向
*        V1.1    2026-12-26   --       4G 平台连接任务与状态接口声明（基于 ML353 MIP）
*        V1.2   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*        V1.3    2026-12-31   --       删除空循环占位任务声明 ecm_test_task_function
*        V1.4    2027-01-01   --       新增 gsm_request_sim_switch()：Web 手动切换 SIM 卡槽请求接口
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _GSM_H_
#define _GSM_H_
#include "config.h"

/* 参数 */
#define GSM_TCP_CONNECT_TIME (3)


/* 函数声明 */
void gsm_task_function(void);

void gsm_tcp_control_function(void);
void gsm_reset_task_function(void);
void gsm_send_tcp_data(uint8_t *data, uint16_t size);
uint8_t  gsm_gst_init_status_function(uint8_t sel);
void gsm_gst_run_status_function(char *buff, uint8_t sel);
uint8_t gsm_data_send_function(uint8_t *buff, uint16_t len);

uint8_t *gsm_get_sim_ccid_function(void);
uint8_t gsm_get_network_connect_status_function(void);

void gsm_set_tcp_cmd(uint8_t cmd);
void gsm_set_network_reset_function(void);
void gsm_set_module_reset_function(void);
void gsm_request_sim_switch(int slot);   /* 手动切换 SIM 卡槽（0=SIM1 外置插卡，1=SIM2 贴片卡，由 gsm 任务执行） */

int8_t gsm_network_status_check(void);
void gsm_get_log_function(void);

/*
 * ECM 模式: 业务层仍按 gsm_* 调用, 编译期重定向到 gsm_ecm.c 的 USB 网卡实现,
 * 原 AT 实现(gsm.c)由 configUSE_ECM_COMM 条件编译屏蔽, 两套逻辑互不干扰。
 */
#if (configUSE_ECM_COMM == 1)
#include "gsm_ecm.h"

#endif


uint8_t gprs_get_csq_function(void);
uint8_t *gprs_get_imei_function(void);

#endif
/******************************************  (END OF FILE) **********************************************/
