/*
*********************************************************************************************************
*    函 数 名: 控制板串口通信协议模块
*    功能说明: ctrl_board.h
*    形    参: V1.0
*    返 回 值: 头文件
*    说    明: 参考 E:/debug/嵌入式/T113_TCP 采集板协议，实现主板与控制板之间的
*              0x0F0F/0xF0F0 成帧、CRC8、0xE1 轮询、0xC1/0xC2 事件、JSON 状态镜像与上报
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-31   --       建立文件；控制板串口协议定义与接口声明
*        V1.1    2026-12-31   --       增加实板链路排障重置接口
*        V1.2    2026-12-31   --       上报装配改对齐 T113 iv_report：固定字段直读镜像、空值不伪造；
*                                     ERR 改由 ctrl_board_build_err 一次生成
*        V1.3    2026-12-31   --       新增 ctrl_board_power_ctrl()：0xD1 电源控制（0关/1开/2重启），
*                                     带链路未通/同命令在飞互斥检查，杜绝假成功
*        V1.4    2026-12-31   --       更正 DS 字段注释：采集板源码口径 1=开 / 2=关
*********************************************************************************************************
*/
#ifndef _CTRL_BOARD_H_
#define _CTRL_BOARD_H_

#include <stdbool.h>
#include <stdint.h>

/* 帧头/帧尾（线上顺序高字节在前，两字节相同，不受字节序影响） */
#define CB_FRAME_HEAD_DOWN      (0xF0F0U)       /* 下行：主板 -> 控制板 */
#define CB_FRAME_HEAD_UP        (0x0F0FU)       /* 上行：控制板 -> 主板 */
#define CB_FRAME_TAIL           (0xFFFFU)

/* 命令字（与 T113_TCP iv_frame.h 一致） */
#define CB_CMD_QUERY            (0xE1U)         /* 查询控制板参数，请求 data=0x00，应答为 JSON */
#define CB_CMD_THRESH           (0xF1U)         /* 下发阈值，载荷为 JSON */
#define CB_CMD_POWER            (0xD1U)         /* 控制电源接口，请求 data=接口序号+控制状态 */
#define CB_CMD_REBOOT           (0xD2U)         /* 设备重启，请求 data=0x00 */
#define CB_CMD_DOOR             (0xC1U)         /* 箱门开启上报，data=0x01 */
#define CB_CMD_EVENT            (0xC2U)         /* 事件上报，data=JSON（含 mcuEvent 标记） */

#define CB_FRAME_DATA_MAX       (1024U)         /* data 段上限 */
#define CB_FRAME_OVERHEAD       (8U)            /* head(2)+cmd(1)+len(2)+crc(1)+tail(2) */
#define CB_FRAME_MAX            (CB_FRAME_OVERHEAD + CB_FRAME_DATA_MAX)
#define CB_ERR_MAX              (128U)          /* 控制板 ERR 故障码原文长度上限 */

/* 链路节拍参数 */
#define CB_POLL_MS              (30000U)        /* 0xE1 周期轮询间隔（对齐 T113_TCP） */
#define CB_POLL_RETRY_MS        (500U)          /* 事件后快速补轮询间隔 */
#define CB_TXN_TIMEOUT_MS       (2000U)         /* 单笔事务应答窗口 */
#define CB_TXN_MAX_RETRIES      (2U)            /* 最多重传次数（共 3 发） */
#define CB_CTRL_TIMEOUT_MS      (300U)          /* 0xD1/0xD2 控制命令短窗口（不重传） */
#define CB_GAP_MS               (500U)          /* 半截帧超时 */
#define CB_ERR_EDGE_MS          (1000U)         /* 故障集合变化补报地板间隔（对齐 T113 1s 防抖） */
#define CB_INFLIGHT_MAX         (4U)            /* 在飞事务槽数 */
#define CB_TASK_PERIOD_MS       (100U)          /* 任务节拍 */
#define CB_CMD_Q_DEPTH          (8U)            /* 外部命令队列深度 */

/* 状态镜像：字段名与 0xE1 JSON 键一一对应，未收到时为 0，有效位见 valid */
typedef struct
{
    float    V;                          /* 输入电压 V */
    float    A;                          /* 输入电流 A */
    float    H;                          /* 湿度 % */
    float    T;                          /* 温度 ℃ */
    int32_t  DS;                         /* 门状态：1=开 / 2=关（采集板源码 com.c 实证口径） */
    int32_t  P;                          /* 箱体姿态 */
    int32_t  SPD;                        /* 防雷：1 / 2 */
    int32_t  PA;                         /* 设备供电 */
    int32_t  PV;                         /* 输入电压状态 */
    char     APOWER[16];                 /* 总功率（源端字符串化小数） */
    char     AKW[16];                    /* 总用电量（源端字符串化小数） */
    char     ERR[CB_ERR_MAX];            /* 故障码原文，如 "2,10100000,30100000" */
    int32_t  hv;                         /* 高压阈值 */
    int32_t  lv;                         /* 低压阈值 */
    int32_t  ov;                         /* 过流阈值 */
    int32_t  tu;                         /* 温度上限 */
    int32_t  tl;                         /* 温度下限（可负） */
    int32_t  hu;                         /* 湿度上限 */
    int32_t  hl;                         /* 湿度下限 */
    int32_t  sl;                         /* 姿态阈值 */
    int32_t  ld;                         /* 漏电阈值 */
    int32_t  RELAY[3];                   /* 三路继电器：1=开 / 2=关 */
    float    CHV[3];                     /* 三路电压 */
    float    CHA[3];                     /* 三路电流 */
    float    POWER[3];                   /* 三路功率 */
    float    ELEC[3];                    /* 三路用电量 */
    int32_t  MIU;                        /* 事件上报的漏电流 */
    int32_t  WATER;                      /* 事件上报的水浸状态 */
} ctrl_board_data_t;

/* valid 位图：区分"未收到"与"真实零值" */
typedef struct
{
    uint32_t V : 1;
    uint32_t A : 1;
    uint32_t H : 1;
    uint32_t T : 1;
    uint32_t DS : 1;
    uint32_t P : 1;
    uint32_t SPD : 1;
    uint32_t PA : 1;
    uint32_t PV : 1;
    uint32_t ERR : 1;
    uint32_t hv : 1;
    uint32_t lv : 1;
    uint32_t ov : 1;
    uint32_t tu : 1;
    uint32_t tl : 1;
    uint32_t hu : 1;
    uint32_t hl : 1;
    uint32_t sl : 1;
    uint32_t ld : 1;
    uint32_t RELAY : 1;
    uint32_t CHV : 1;
    uint32_t CHA : 1;
    uint32_t POWER : 1;
    uint32_t ELEC : 1;
    uint32_t MIU : 1;
    uint32_t WATER : 1;
} ctrl_board_valid_t;

typedef struct
{
    ctrl_board_data_t  data;
    ctrl_board_valid_t valid;
    uint32_t           update_tick;      /* 最近一次全量刷新的 (uint32_t)(esp_timer_get_time() / 1000) */
} ctrl_board_status_t;

typedef struct
{
    uint32_t frames;       /* 通过 CRC 与帧尾校验的完整帧 */
    uint32_t crc_err;
    uint32_t tail_err;
    uint32_t too_long;
    uint32_t noise;
    uint32_t resets;       /* 帧超时复位次数 */
    uint32_t polls;        /* 发出的 0xE1 次数 */
    uint32_t poll_ok;      /* 收到的 0xE1 应答次数 */
    uint32_t poll_timeout; /* 0xE1 超时次数 */
    uint32_t events;       /* 0xC1/0xC2 事件帧数 */
    uint32_t rx_bytes;
    uint32_t tx_bytes;
    uint32_t age_ms;       /* 距最近一次收到字节的毫秒数 */
    uint8_t  link_up;      /* 最近一帧 CRC 通过即置 1 */
} ctrl_board_stats_t;

/* 供外部调用的公开接口 */
void ctrl_board_init(void);                                         /* 初始化镜像、帧解析器与命令队列（幂等） */
void ctrl_board_task_create(void);                                  /* 创建控制板通信任务 */
bool ctrl_board_snapshot(ctrl_board_status_t *out);                 /* 临界区拷贝状态镜像 */
bool ctrl_board_stats(ctrl_board_stats_t *out);                     /* 拷贝链路统计 */
int ctrl_board_send_cmd(uint8_t cmd, const void *data, uint16_t len); /* 入队一条下行命令（异步发送） */
int ctrl_board_send_thresh(const char *json, uint16_t len);         /* 下发 0xF1 阈值 JSON */
int ctrl_board_power_ctrl(uint8_t ch, uint8_t status);             /* 0xD1 电源控制：ch 1~3，status 0=断/1=开/2=重启；0=已入队，<0 失败 */
void ctrl_board_request_poll(void);                                 /* 请求尽快补发一次 0xE1 */
int ctrl_board_build_frame(uint8_t cmd, const void *data, uint16_t len,
                           uint8_t *out, uint32_t out_size);        /* 组下行帧（单测/调试） */
void ctrl_board_append_report(uint8_t *data, uint16_t cap);         /* 追加 T113 恒长字段 V/A/APOWER/AKW/H/T/P/DS/RELAY/CHV/CHA/POWER/ELEC（不含 CSQ/ERR） */
void ctrl_board_build_err(char *out, uint16_t cap);                 /* 生成合并后 ERR 值串（N,code1,... 或 0，不含 ERR= 与分号） */
void ctrl_board_reset_diag(void);                                   /* 重置成帧器与统计计数（实板排障） */

#endif
/******************************************  (END OF FILE) **********************************************/
