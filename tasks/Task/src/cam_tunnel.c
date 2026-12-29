/*
*********************************************************************************************************
*    函 数 名: 4G 内网穿透隧道客户端（接口适配层）
*    功能说明: cam_tunnel.c
*    形    参: V1.10
*    返 回 值: 隧道参数变更通知、运行状态、统计与摄像机连通状态查询接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.9    2026-12-08   zb/zh    删除测速接口声明
*        V1.10   2026-12-26   --       ESP32-P4 适配：当前 4G 走 ML353 AT Socket(MIP)，不走 USB ECM 网卡，
*                                      隧道任务在 configUSE_ECM_COMM=0 下默认不创建；保留完整接口与状态机供调用
*        V1.11   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                      app_biz.h/appconfig.h）
*********************************************************************************************************
*/
#include "main.h"
#include "cam_tunnel.h"

static volatile cam_tunnel_state_e s_tunnel_state = CAM_TUNNEL_ST_OFF;
static volatile uint32_t s_tunnel_blocked = 0;
static volatile uint32_t s_tunnel_bytes = 0;
static volatile uint8_t  s_tunnel_streams = 0;
static volatile uint32_t s_reload_seq = 0;

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_task
*    功能说明: 隧道任务入口；configUSE_ECM_COMM=0 时保持关闭状态并周期休眠
*    形    参: pvParameters 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
void cam_tunnel_task(void *pvParameters)
{
    (void)pvParameters;
    uint32_t last_reload = s_reload_seq;

    for (;;) {
        tunnel_param_t *tp = app_get_tunnel_param_function();
#if (configUSE_ECM_COMM == 1)
        (void)tp;
        (void)last_reload;
        s_tunnel_state = CAM_TUNNEL_ST_WAIT_NET;
        vTaskDelay(pdMS_TO_TICKS(1000));
#else
        (void)tp;
        last_reload = s_reload_seq;
        (void)last_reload;
        s_tunnel_state = CAM_TUNNEL_ST_OFF;
        vTaskDelay(pdMS_TO_TICKS(1000));
#endif
    }
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_reload
*    功能说明: 参数被修改后递增重载序号，通知隧道任务按新参数重连
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void cam_tunnel_reload(void)
{
    s_reload_seq++;
}

/*******************************************************************************************************
*    函 数 名: cam_tunnel_get_state
*    功能说明: cam_tunnel_get_state（业务接口实现）
*    形    参: 无
*    返 回 值: cam_tunnel_state_e
*******************************************************************************************************/
cam_tunnel_state_e cam_tunnel_get_state(void)
{
    return s_tunnel_state;
}

/*******************************************************************************************************
*    函 数 名: cam_tunnel_get_stat
*    功能说明: cam_tunnel_get_stat（业务接口实现）
*    形    参: blocked、bytes、streams
*    返 回 值: void
*******************************************************************************************************/
void cam_tunnel_get_stat(uint32_t *blocked, uint32_t *bytes, uint8_t *streams)
{
    if (blocked != NULL) *blocked = s_tunnel_blocked;
    if (bytes != NULL)   *bytes = s_tunnel_bytes;
    if (streams != NULL) *streams = s_tunnel_streams;
}

/*
*********************************************************************************************************
*    函 数 名: cam_tunnel_get_cam_state
*    功能说明: 查询摄像机连通状态（取 det 模块已有网络检测结果）
*    形    参: idx 摄像机序号 0~5
*    返 回 值: CAM_TUNNEL_CAM_UNKNOWN / CAM_TUNNEL_CAM_OK / CAM_TUNNEL_CAM_FAIL
*********************************************************************************************************
*/
uint8_t cam_tunnel_get_cam_state(uint8_t idx)
{
    if (idx >= CAM_TUNNEL_CAM_MAX) {
        return CAM_TUNNEL_CAM_UNKNOWN;
    }
    uint8_t ip[4] = {0};
    if (app_get_camera_function(ip, idx) != 0) {
        return CAM_TUNNEL_CAM_UNKNOWN;
    }
    if (ip[0] == 0 && ip[1] == 0 && ip[2] == 0 && ip[3] == 0) {
        return CAM_TUNNEL_CAM_UNKNOWN;
    }
    if (eth_get_network_cable_status() == 0) {
        return CAM_TUNNEL_CAM_FAIL;
    }
    uint8_t st = det_get_camera_status(idx);
    if (st == NET_STATUS_NORMAL) return CAM_TUNNEL_CAM_OK;
    if (st == NET_STATUS_FAULT)  return CAM_TUNNEL_CAM_FAIL;
    return CAM_TUNNEL_CAM_UNKNOWN;
}

/******************************************  (END OF FILE) **********************************************/
