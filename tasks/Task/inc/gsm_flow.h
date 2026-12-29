/*
*********************************************************************************************************
*    函 数 名: 4G 模块全流程状态追踪接口
*    功能说明: gsm_flow.h（对齐参考工程 General_Version/main 的 GPRS_COMM_STATUS_E 与"无线网络"页）
*    形    参: 无
*    返 回 值: 声明 4G 模组每个 AT 流程步骤、AT 指令日志与只读快照接口，供 Web 界面展示
*    修改记录 :
*        V1.0    2026-12-28   --       新建文件：18 个 4G 流程步骤、模组信息快照与 32 条 AT 指令追踪缓冲
*        V1.1    2026-12-29   --       步骤 15/16 注释改为 PPP 拨号 / lwIP socket 数据收发（MIP 指令集不可用）
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _GSM_FLOW_H_
#define _GSM_FLOW_H_

#include <stdbool.h>
#include <stdint.h>

#define GSM_FLOW_STEP_COUNT         18
#define GSM_FLOW_AT_LOG_MAX         32
#define GSM_FLOW_CMD_MAX            96
#define GSM_FLOW_RSP_MAX            160
#define GSM_FLOW_DETAIL_MAX         64

/* 4G 模块完整流程（对齐参考工程 GPRS_BOOT ~ GPRS_SUCCESS，并补充平台 TCP 通信流程） */
typedef enum
{
    GSM_FLOW_BOOT = 0,              /* PWRKEY/RESET 开机 */
    GSM_FLOW_COMM_CHECK,            /* AT 通信检测 / ATE0 */
    GSM_FLOW_SIM_SELECT,            /* AT*SELECTSIMSLOT 选卡 */
    GSM_FLOW_SIM_READY,             /* AT+CPIN? SIM 就绪 */
    GSM_FLOW_ICCID,                 /* AT*ICCID? 读卡号 */
    GSM_FLOW_CFUN,                  /* AT+CFUN? 协议栈 */
    GSM_FLOW_CEREG,                 /* AT+CEREG? 网络注册 */
    GSM_FLOW_CCLK,                  /* AT+CCLK? 模组时间 */
    GSM_FLOW_MIPCALL_CHECK,         /* AT+CGACT? PDP 状态 */
    GSM_FLOW_PDP_ACTIVATE,          /* AT+CGDCONT / AT+CGACT=1,1 PDP 激活 */
    GSM_FLOW_CGPADDR,               /* AT+CGPADDR=1 获取 IP */
    GSM_FLOW_MODEL,                 /* AT+CGMM 模块型号 */
    GSM_FLOW_IMEI,                  /* AT+CGSN 模块 IMEI */
    GSM_FLOW_CSQ,                   /* AT+CSQ 信号强度 */
    GSM_FLOW_PLATFORM_CONNECT,      /* PPP 拨号 + lwIP socket 平台 TCP 连接 */
    GSM_FLOW_DATA_TRANSFER,         /* socket send/recv 平台数据收发 */
    GSM_FLOW_DISCONNECT_RESET,      /* socket 断链 / PPP 掉线 / 硬件复位 */
    GSM_FLOW_READY,                 /* 模组初始化完成 */
    GSM_FLOW_STEP_MAX
} gsm_flow_step_t;

/* 步骤状态：0-未开始 1-进行中 2-成功 3-失败 */
typedef struct
{
    uint8_t state;
    uint32_t last_ms;
    uint32_t retries;
    char detail[GSM_FLOW_DETAIL_MAX];
} gsm_flow_step_state_t;

typedef struct
{
    uint32_t seq;
    uint32_t time_ms;
    uint8_t result;                 /* 0-OK 1-FAIL 2-TIMEOUT */
    char cmd[GSM_FLOW_CMD_MAX];
    char rsp[GSM_FLOW_RSP_MAX];
} gsm_flow_at_log_t;

typedef struct
{
    uint8_t flow_state;             /* 0-初始化中 1-就绪 2-异常重试 */
    uint8_t current_step;           /* 当前 gsm_flow_step_t */
    uint8_t sim_state;              /* 同参考 status.sim：0-异常 1-就绪 2-未插卡 */
    uint8_t net_state;              /* 同参考 status.net：1-已注册 */
    uint8_t tcp_state;              /* 平台 TCP：0-未连接 1-已连接 */
    uint8_t pdp_state;              /* PDP：1-已激活 */
    uint8_t csq;                    /* CSQ 0~31，99 未知 */
    uint8_t cereg;                  /* CEREG stat */
    uint8_t sim_slot;               /* 0-SIM1 外置插卡（优先），1-SIM2 贴片卡（回退） */
    uint32_t generation;            /* +MATREADY/硬件复位代数 */
    uint32_t reset_count;           /* 硬件复位次数 */
    uint32_t urc_count;             /* 已处理 URC 数 */
    uint32_t at_seq;                /* 已执行 AT 指令序号 */
    uint32_t uptime_ms;             /* 流程记录启动时长 */
    char ip[20];
    char ccid[24];
    char imei[20];
    char model[40];
    char firmware[40];
    char cclk[32];
    char server_addr[96];
    char last_error[96];
    gsm_flow_step_state_t steps[GSM_FLOW_STEP_COUNT];
    gsm_flow_at_log_t at_log[GSM_FLOW_AT_LOG_MAX];
    uint8_t at_log_count;           /* 环形缓冲中有效条数（按 seq 升序） */
} gsm_flow_snapshot_t;

/* 初始化流程追踪并注册 ml353 AT 指令回调（在 gsm 任务启动时调用一次） */
void gsm_flow_init(void);
/* 开始新一轮模组初始化时清空步骤状态（保留 AT 指令日志历史） */
void gsm_flow_reset_steps(void);
/* 更新指定步骤的状态与说明 */
void gsm_flow_set_step(gsm_flow_step_t step, uint8_t state, const char *detail);
/* 仅更新当前步骤指针 */
void gsm_flow_set_current(gsm_flow_step_t step);
/* 记录最近一次异常原因 */
void gsm_flow_set_error(const char *err);
/* 从 ml353 驱动缓存同步模组静态/动态信息（不触发 AT 通信） */
void gsm_flow_sync_info(void);
/* 更新平台 TCP 链路状态与地址 */
void gsm_flow_set_tcp(bool connected, const char *server_addr);
/* 获取只读快照（拷贝，可在 httpd 线程安全调用） */
void gsm_flow_get_snapshot(gsm_flow_snapshot_t *out);
/* 获取当前流程步骤编号 */
uint8_t gsm_flow_get_current(void);
/* 获取流程步骤中文名称（Web 显示用） */
const char *gsm_flow_step_name(gsm_flow_step_t step);

#endif
/******************************************  (END OF FILE) **********************************************/
