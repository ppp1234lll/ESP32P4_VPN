/*
*********************************************************************************************************
*    函 数 名: 4G 模块全流程状态追踪实现
*    功能说明: gsm_flow.c（记录 18 个 4G 流程步骤、模组信息与最近 32 条 AT 指令，供 Web 实时展示）
*    形    参: 无
*    返 回 值: 无
*    修改记录 :
*        V1.0    2026-12-28   --       新建文件：流程状态机快照与 AT 指令环形日志，对齐参考工程
*                                      GPRS_COMM_STATUS_E / gprs_status_t / gprs_log_t
*        V1.1    2026-12-28   --       步骤 9/10 名称改为 CGACT? / CGACT=1,1（OneMO ML353 无 MIPCALL）
*        V1.2    2026-12-29   --       步骤 15/16 名称由 MIPOPEN/MIPSEND 改为 PPP 拨号与 Socket 收发（改走 PPP 方案）
*        V1.3    2026-12-30   --       步骤 15/16 名称改为 RNDIS 拨号与 Socket 收发（数据面改为 USB RNDIS）
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"
#include "gsm_flow.h"

static const char *const s_step_names[GSM_FLOW_STEP_COUNT] = {
    "开机上电 (BOOT)",
    "AT 通信检测 (ATE0)",
    "选择 SIM 卡槽",
    "SIM 卡就绪 (CPIN)",
    "读取 ICCID",
    "协议栈使能 (CFUN)",
    "网络注册 (CEREG)",
    "同步模组时间 (CCLK)",
    "查询 PDP 状态 (CGACT?)",
    "激活 PDP (CGACT=1,1)",
    "获取本地 IP (CGPADDR)",
    "查询模块型号 (CGMM)",
    "查询模块 IMEI (CGSN)",
    "查询信号强度 (CSQ)",
    "平台 TCP 连接 (RNDIS/Socket)",
    "平台数据收发 (RNDIS Socket)",
    "断链与复位处理",
    "模组初始化完成 (READY)"
};

static StaticSemaphore_t s_mutex_storage;
static SemaphoreHandle_t s_mutex;
static gsm_flow_snapshot_t s_flow;
static uint32_t s_start_ms = 0;
static bool s_inited = false;

/* ***************************** 内部辅助 ***************************** */

static bool flow_lock(uint32_t timeout_ms)
{
    return (s_mutex != NULL) && (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(timeout_ms)) == pdTRUE);
}

static void flow_unlock(void)
{
    if (s_mutex != NULL) {
        xSemaphoreGive(s_mutex);
    }
}

static void flow_copy_safe(char *dst, size_t dst_size, const char *src)
{
    if (dst == NULL || dst_size == 0) {
        return;
    }
    dst[0] = '\0';
    if (src == NULL) {
        return;
    }
    size_t n = 0;
    while (src[n] && n < dst_size - 1) {
        /* JSON 展示用：将控制字符统一替换为空格，避免非法 UTF-8/转义问题 */
        unsigned char c = (unsigned char)src[n];
        dst[n] = (c < 0x20 || c == 0x7F) ? ' ' : (char)c;
        ++n;
    }
    dst[n] = '\0';
}

static uint32_t flow_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

/* ***************************** AT 指令追踪回调（驱动层注册） ***************************** */

static void gsm_flow_on_at_trace(uint32_t seq, const char *cmd, const char *rsp,
                                 ml353_trace_result_t result, uint32_t time_ms)
{
    if (!s_inited || !flow_lock(10)) {
        return;
    }
    uint8_t idx = (uint8_t)(seq % GSM_FLOW_AT_LOG_MAX);
    gsm_flow_at_log_t *e = &s_flow.at_log[idx];
    e->seq = seq;
    e->time_ms = time_ms;
    e->result = (uint8_t)result;
    flow_copy_safe(e->cmd, sizeof(e->cmd), cmd);
    flow_copy_safe(e->rsp, sizeof(e->rsp), rsp);
    s_flow.at_seq = seq;
    if (s_flow.at_log_count < GSM_FLOW_AT_LOG_MAX) {
        ++s_flow.at_log_count;
    }
    flow_unlock();
}

/* ***************************** 对外接口 ***************************** */

void gsm_flow_init(void)
{
    if (!s_inited) {
        s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_storage);
        s_start_ms = flow_now_ms();
        s_inited = true;
        ml353_set_at_trace_cb(gsm_flow_on_at_trace);
    }
    gsm_flow_reset_steps();
}

void gsm_flow_reset_steps(void)
{
    if (!s_inited) {
        return;
    }
    if (!flow_lock(100)) {
        return;
    }
    memset(s_flow.steps, 0, sizeof(s_flow.steps));
    s_flow.flow_state = 0;
    s_flow.current_step = GSM_FLOW_BOOT;
    s_flow.last_error[0] = '\0';
    s_flow.server_addr[0] = '\0';
    flow_unlock();
}

void gsm_flow_set_step(gsm_flow_step_t step, uint8_t state, const char *detail)
{
    if (!s_inited || step >= GSM_FLOW_STEP_COUNT) {
        return;
    }
    if (!flow_lock(100)) {
        return;
    }
    gsm_flow_step_state_t *st = &s_flow.steps[step];
    st->state = state;
    st->last_ms = flow_now_ms();
    if (state == 3) {
        ++st->retries;
        s_flow.flow_state = 2;
    }
    flow_copy_safe(st->detail, sizeof(st->detail), detail);
    s_flow.current_step = (uint8_t)step;
    if (step == GSM_FLOW_READY && state == 2) {
        s_flow.flow_state = 1;
    }
    flow_unlock();
}

void gsm_flow_set_current(gsm_flow_step_t step)
{
    if (!s_inited || step >= GSM_FLOW_STEP_COUNT) {
        return;
    }
    if (!flow_lock(20)) {
        return;
    }
    s_flow.current_step = (uint8_t)step;
    flow_unlock();
}

void gsm_flow_set_error(const char *err)
{
    if (!s_inited || !flow_lock(50)) {
        return;
    }
    flow_copy_safe(s_flow.last_error, sizeof(s_flow.last_error), err);
    s_flow.flow_state = 2;
    flow_unlock();
}

void gsm_flow_sync_info(void)
{
    if (!s_inited || !flow_lock(50)) {
        return;
    }
    ml353_info_t info;
    ml353_get_info(&info);
    s_flow.csq = (uint8_t)info.csq;
    s_flow.cereg = (uint8_t)info.cereg;
    s_flow.sim_slot = (uint8_t)info.sim_slot;
    s_flow.net_state = (info.cereg == 1 || info.cereg == 5) ? 1U : 0U;
    s_flow.sim_state = (info.ccid[0] != '\0') ? 1U : 0U;
    s_flow.pdp_state = info.pdp_ready ? 1U : 0U;
    s_flow.generation = info.generation;
    s_flow.reset_count = info.reset_count;
    s_flow.urc_count = info.urc_count;
    s_flow.at_seq = info.at_seq;
    flow_copy_safe(s_flow.ip, sizeof(s_flow.ip), info.ip);
    flow_copy_safe(s_flow.ccid, sizeof(s_flow.ccid), info.ccid);
    flow_copy_safe(s_flow.imei, sizeof(s_flow.imei), info.imei);
    flow_copy_safe(s_flow.model, sizeof(s_flow.model), info.model);
    flow_copy_safe(s_flow.firmware, sizeof(s_flow.firmware), info.firmware);
    flow_copy_safe(s_flow.cclk, sizeof(s_flow.cclk), info.cclk);
    flow_unlock();
}

void gsm_flow_set_tcp(bool connected, const char *server_addr)
{
    if (!s_inited || !flow_lock(50)) {
        return;
    }
    s_flow.tcp_state = connected ? 1U : 0U;
    if (server_addr != NULL) {
        flow_copy_safe(s_flow.server_addr, sizeof(s_flow.server_addr), server_addr);
    }
    flow_unlock();
}

void gsm_flow_get_snapshot(gsm_flow_snapshot_t *out)
{
    if (out == NULL) {
        return;
    }
    if (!s_inited || !flow_lock(20)) {
        memset(out, 0, sizeof(*out));
        out->csq = 99;
        return;
    }
    s_flow.uptime_ms = flow_now_ms() - s_start_ms;
    *out = s_flow;
    flow_unlock();
}

uint8_t gsm_flow_get_current(void)
{
    if (!s_inited) {
        return 0;
    }
    return s_flow.current_step;
}

const char *gsm_flow_step_name(gsm_flow_step_t step)
{
    if (step >= GSM_FLOW_STEP_COUNT) {
        return "未知步骤";
    }
    return s_step_names[step];
}
/******************************************  (END OF FILE) **********************************************/
