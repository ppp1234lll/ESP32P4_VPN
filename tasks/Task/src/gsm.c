/*
*********************************************************************************************************
*    函 数 名: 4G 无线通信业务链路模块
*    功能说明: gsm.c（参考工程 gsm.c 的 ESP32-P4 AT Socket 移植版）
*    形    参: V1.3
*    返 回 值: 基于 ML353 ml353.c 原生 AT+MIP* Socket 的平台 TCP 长连接、SIM/注册/CSQ/ICCID/IMEI 管理与无线任务调度
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-01   zb/zh    参考工程初始版本
*        V1.3    2026-12-26   --       移植 ESP32-P4：平台 TCP 走 ML353 MIP link 0(ML353_TCP_LINK_PLATFORM)，
*                                      OTA 走 link 1、上传走 link 3；由 ml353.c 递归互斥锁串行化 AT 操作；
*                                      监控 ml353_get_generation() 处理模组自重启恢复
*        V1.4   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*        V1.5   2026-12-28   --       驱动改用 esp_modem 官方组件；初始化流程对齐参考工程 14 步，
*                                      每步状态与 AT 指令日志上报 gsm_flow 供 Web 界面实时展示
*        V1.6   2026-12-28   --       gsm_tcp_control_function 中 AT+MIPOPEN / 已连接 两条 detail
*                                      日志对 outside_iporname 加 %.40s 精度限定，修复
*                                      -Werror=format-truncation 编译错误
*        V1.7   2026-12-28   --       SIM 选卡对齐双卡策略：先探测 SIM1 外置插卡，不存在则回退 SIM2
*                                      贴片卡，并在 4G 流程页展示实际选中的卡槽
*        V1.8   2026-12-28   --       修复 ICCID 读不到导致 4G 流程反复重启与 SIM 反复切换：读卡号指令改为
*                                      模组实际支持的 AT+ICCID，按 "+ICCID:" 前缀提取纯数字卡号
*        V1.9   2026-12-28   --       SIM 选择说明对齐 CPIN 驻留策略，SIM 未就绪失败详情带出 CPIN 应答原文
*        V2.0   2026-12-28   --       ICCID 指令按 OneMO 官方 SDK 修正为 AT*ICCID? 并兼容引号应答解析；
*                                      同步修复 IMEI 解析误取 "+CGSN:" 前缀；ICCID 失败日志带出 ret 与原文
*        V2.1   2026-12-28   --       修复 PDP 卡死：OneMO ML353 无 MIPCALL 指令，第 9/10 步改为标准
*                                      AT+CGACT? 与 AT+CGDCONT/AT+CGACT=1,1
*        V2.2   2026-12-28   --       MIPOPEN 超时由 10s 提到 20s（域名解析约 8s），失败详情带出
*                                      esp_err_to_name 错误码，便于 Web 流程页直接看到失败类型
*        V2.3   2026-12-29   --       4G TCP 改走 PPP 方案：ml353_tcp_open(link 0) 内部触发 PPP 拨号+等 IP，
*                                      数据模式下暂停 5s AT 轮询；复位/切有线/网络重拨时 ml353_ppp_stop 收回
*                                      命令模式；新增 PPP 掉线监测（整轮重初始化）；流程日志文案改为 PPP/socket
*        V2.4   2026-12-29   --       修复冷启动卡在 CFUN 步骤：模组冷启动默认 CFUN=5，AT+CFUN=1 射频初始化
*                                      可能超过 2s 才回 OK；第 6 步改为 CFUN? 非 1 时主动补发 AT+CFUN=1（8s 超时）
*                                      并最多重试 3 次，避免 bringup 反复失败
*        V2.5   2026-12-30   --       4G 数据通道改为 USB RNDIS 网卡：ml353_ppp_is_data_mode 恒为 false，
*                                      UART 常驻 AT 态（CSQ/CEREG 在线可查）；链路掉线/连接日志文案改为 RNDIS
*        V2.6    2026-12-31   --       删除纯延时死循环占位任务 ecm_test_task_function（从未被创建，无实际功能）
*        V2.7    2026-12-31   --       4G 时间同步落地到芯片 RTC：开机第 8 步 AT+CCLK? 解析并写入 rtc_set_time()；
*                                      新增每天 01:00（北京时间）自动同步一次机制（按 CCLK 时区偏移换算 UTC 再转北京时间）
*        V2.8    2027-01-01   --       新增 gsm_request_sim_switch()：Web 手动切换 SIM 卡槽，gsm 任务执行 ml353_select_sim
*                                      切卡、NVS 持久化首选卡槽、清空 ICCID/IMEI 缓存、清除 RNDIS 租约并重新走全流程初始化；
*                                      启动时读取 NVS 首选卡槽下发 ml353_set_sim_pref()
*********************************************************************************************************
*/
#include "main.h"
#include "ml353_rndis.h"
#include "gsm.h"
#include "gsm_flow.h"

static const char *const GSM_TAG = "gsm";

#define GSM_INIT_STEP_BOOT          0
#define GSM_INIT_STEP_SIM           1
#define GSM_INIT_STEP_SIGNAL        2
#define GSM_INIT_STEP_CEREG         3
#define GSM_INIT_STEP_PDP           7
#define GSM_INIT_STEP_READY         6

static volatile uint8_t s_gsm_tcp_status = 0;   /* 0-未连接 1-已连接 */
static volatile uint8_t s_gsm_tcp_cmd = 1;      /* 1-允许 4G TCP 通信 */
static volatile uint8_t s_gsm_net_reset = 0;
static volatile uint8_t s_gsm_module_reset = 0;
static volatile uint8_t s_gsm_sim_switch = 0;   /* 手动切卡请求：0-无 1-切 SIM1 外置插卡 2-切 SIM2 贴片卡 */
static volatile uint8_t s_gsm_init_step = GSM_INIT_STEP_BOOT;

static uint8_t s_gsm_ccid[24] = {0};
static uint8_t s_gsm_imei[32] = {0};
static int s_gsm_csq = 99;
static uint32_t s_last_gen = 0;
static uint32_t s_next_mip_open_ms = 0;
static uint32_t s_last_info_refresh_ms = 0;

/*
*********************************************************************************************************
*    函 数 名: gsm_parse_at_quoted
*    功能说明: 从 AT 应答中提取第一个双引号字符串或纯数字串
*********************************************************************************************************
*/
static bool gsm_extract_token(const char *rsp, char *out, size_t out_size)
{
    if (rsp == NULL || out == NULL || out_size == 0) return false;
    const char *p = rsp;
    while (*p && (*p == ' ' || *p == '\r' || *p == '\n')) p++;
    if (*p == '"') {
        p++;
        size_t n = 0;
        while (*p && *p != '"' && n < out_size - 1) out[n++] = *p++;
        out[n] = '\0';
        return n > 0;
    }
    size_t n = 0;
    while (*p && *p != '\r' && *p != '\n' && *p != ' ' && n < out_size - 1) out[n++] = *p++;
    out[n] = '\0';
    return n > 0;
}

/* 从 AT*ICCID? 应答中提取纯数字卡号（兼容 *ICCID: "8986..." / 裸数字 / 带引号） */
static bool gsm_parse_iccid(const char *rsp, char *out, size_t out_size)
{
    if (rsp == NULL || out == NULL || out_size == 0) return false;
    const char *p = strstr(rsp, "ICCID:");
    if (p != NULL) {
        p = strchr(p, ':') + 1;
    } else {
        p = rsp;
    }
    size_t n = 0;
    while (*p && n < out_size - 1) {
        if (*p >= '0' && *p <= '9') {
            out[n++] = *p;
        }
        ++p;
    }
    out[n] = '\0';
    return n >= 10; /* ICCID 标准 19~20 位，至少 10 位才算有效卡号 */
}

/* 从 +CGSN: 应答中提取 IMEI 数字串 */
static bool gsm_parse_imei(const char *rsp, char *out, size_t out_size)
{
    if (rsp == NULL || out == NULL || out_size == 0) return false;
    const char *p = strstr(rsp, "CGSN:");
    p = (p != NULL) ? (strchr(p, ':') + 1) : rsp;
    size_t n = 0;
    while (*p && n < out_size - 1) {
        if (*p >= '0' && *p <= '9') out[n++] = *p;
        ++p;
    }
    out[n] = '\0';
    return n >= 14;
}

/*******************************************************************************************************
*    函 数 名: gsm_refresh_sim_info
*    功能说明: gsm_refresh_sim_info（业务接口实现）
*    形    参: 无
*    返 回 值: static void
*******************************************************************************************************/
static void gsm_refresh_sim_info(void)
{
    char rsp[128] = {0};

    if (s_gsm_ccid[0] == '\0') {
        if (ml353_at("AT*ICCID?", rsp, sizeof(rsp), 2000) == ESP_OK) {
            (void)gsm_parse_iccid(rsp, (char *)s_gsm_ccid, sizeof(s_gsm_ccid));
        }
    }
    if (s_gsm_imei[0] == '\0') {
        if (ml353_at("AT+CGSN", rsp, sizeof(rsp), 2000) == ESP_OK) {
            (void)gsm_parse_imei(rsp, (char *)s_gsm_imei, sizeof(s_gsm_imei));
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: gsm_bringup_module
*    功能说明: 执行一次完整的模组开机、选卡、SIM 就绪、网络注册与 PDP 激活流程
*    形    参: pvTaskHandle 调用任务句柄（用于启动过程周期性喂狗）
*    返 回 值: true 模组网络与 PDP 就绪，false 未完成（外层循环重试）
*********************************************************************************************************
*/
/* 记录某一步失败并更新流程状态（返回 false 让外层重试） */
static bool gsm_step_fail(gsm_flow_step_t step, const char *msg)
{
    char detail[GSM_FLOW_DETAIL_MAX];
    snprintf(detail, sizeof(detail), "%s", msg ? msg : "FAIL");
    gsm_flow_set_step(step, 3, detail);
    gsm_flow_set_error(msg);
    ESP_LOGW(GSM_TAG, "4G flow [%s] failed: %s", gsm_flow_step_name(step), detail);
    return false;
}

static int s_last_rtc_sync_day = 0;          /* 最近一次成功同步的日期键（year*1000 + 年内第几天），防止当天重复同步 */
static uint32_t s_last_daily_rtc_check_ms = 0; /* 每日 01:00 定时同步检查节流（30s 一次） */
static uint32_t s_daily_rtc_retry_ms = 0;    /* 每日 01:00 同步失败后的下次允许重试时间（ms） */

/*
*********************************************************************************************************
*    函 数 名: gsm_days_from_civil
*    功能说明: 公历日期换算为自 1970-01-01 起的天数（Howard Hinnant 算法）
*********************************************************************************************************
*/
static int64_t gsm_days_from_civil(int y, int m, int d)
{
    y -= (m <= 2) ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153U * (unsigned)(m + (m > 2 ? -3 : 9)) + 2U) / 5U + (unsigned)d - 1U;
    const unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}

/*
*********************************************************************************************************
*    函 数 名: gsm_day_of_year
*    功能说明: 计算日期在当年的序号（1 月 1 日为第 0 天），用于按天去重
*********************************************************************************************************
*/
static int gsm_day_of_year(int year, int month, int day)
{
    static const int mdays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int yday = day - 1;
    for (int m = 1; m < month && m <= 12; ++m) {
        int d = mdays[m - 1];
        if (m == 2 && ((year % 4 == 0 && year % 100 != 0) || (year % 400 == 0))) {
            d = 29;
        }
        yday += d;
    }
    return yday;
}

/*
*********************************************************************************************************
*    函 数 名: gsm_sync_rtc_from_cclk
*    功能说明: 解析 AT+CCLK? 应答并写入芯片 RTC。ML353A 实测返回如 +CCLK: "26/12/31,05:47:12+32"
*              （北京时间 13:47 时查询），即引号内时钟字段本身就是 UTC 时间，末尾 +32/-32 只是网络
*              时区标识（与参考工程 GPRS.c 忽略 ±zz 后 +8h 的做法一致）。这里把时钟字段按 UTC 计算
*              epoch 后加 8 小时转北京时间，再交 rtc_set_time()（本机 RTC 存北京时间）。
*              年份早于 2024（模组尚未网络授时）视为未就绪，拒绝写入。
*    形    参: rsp : AT+CCLK? 原始应答字符串
*    返 回 值: true 成功写入 RTC，false 格式非法或时间未就绪
*********************************************************************************************************
*/
static bool gsm_sync_rtc_from_cclk(const char *rsp)
{
    if (rsp == NULL) {
        return false;
    }
    const char *p = strstr(rsp, "+CCLK:");
    if (p == NULL) {
        return false;
    }
    p += 7;
    while (*p == ' ' || *p == '\t' || *p == '"' || *p == '\r' || *p == '\n') {
        ++p;
    }

    int yy = 0, mo = 0, dd = 0, hh = 0, mm = 0, ss = 0;
    int n = sscanf(p, "%d/%d/%d,%d:%d:%d", &yy, &mo, &dd, &hh, &mm, &ss);
    if (n != 6) {
        ESP_LOGW(GSM_TAG, "CCLK parse failed (%d fields): %s", n, rsp);
        return false;
    }

    int year = 2000 + yy;
    if (year < 2024 || year > 2099 || mo < 1 || mo > 12 || dd < 1 || dd > 31 ||
        hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 59) {
        ESP_LOGW(GSM_TAG, "CCLK time invalid or not ready, skip RTC set: %s", rsp);
        return false;
    }

    int64_t utc_epoch = gsm_days_from_civil(year, mo, dd) * 86400LL +
                        (int64_t)hh * 3600LL + (int64_t)mm * 60LL + (int64_t)ss;
    time_t bj_epoch = (time_t)(utc_epoch + 8LL * 3600LL);
    struct tm tmv;
    if (gmtime_r(&bj_epoch, &tmv) == NULL) {
        return false;
    }
    RTC_Time r = {
        .year = tmv.tm_year + 1900,
        .month = tmv.tm_mon + 1,
        .day = tmv.tm_mday,
        .hour = tmv.tm_hour,
        .minute = tmv.tm_min,
        .second = tmv.tm_sec,
        .weekday = tmv.tm_wday,
    };
    rtc_set_time(&r);
    s_last_rtc_sync_day = r.year * 1000 + gsm_day_of_year(r.year, r.month, r.day);
    ESP_LOGI(GSM_TAG, "RTC synced from 4G CCLK (UTC->UTC+8): %04d-%02d-%02d %02d:%02d:%02d (raw=%s)",
             r.year, r.month, r.day, r.hour, r.minute, r.second, rsp);
    return true;
}

/*
*********************************************************************************************************
*    函 数 名: gsm_daily_rtc_sync_poll
*    功能说明: 每天 01:00（北京时间）从 4G 模组同步一次芯片 RTC：在 01:00~01:04 窗口内触发，
*              当天成功同步一次即不再重复；若查询/解析失败（如模组暂时忙）每 60s 重试直到窗口结束。
*********************************************************************************************************
*/
static void gsm_daily_rtc_sync_poll(void)
{
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    if ((uint32_t)(now_ms - s_last_daily_rtc_check_ms) < 30000U) {
        return;
    }
    s_last_daily_rtc_check_ms = now_ms;

    RTC_Time local_now;
    rtc_get_time(&local_now);
    if (local_now.year < 2024 || local_now.hour != 1 || local_now.minute >= 5) {
        return;
    }
    int today_key = local_now.year * 1000 + gsm_day_of_year(local_now.year, local_now.month, local_now.day);
    if (today_key == s_last_rtc_sync_day || (int32_t)(now_ms - s_daily_rtc_retry_ms) < 0) {
        return;
    }

    char cclk_rsp[160] = {0};
    ESP_LOGI(GSM_TAG, "Daily 01:00 RTC sync triggered (AT+CCLK?)");
    if (ml353_at("AT+CCLK?", cclk_rsp, sizeof(cclk_rsp), 3000) == ESP_OK && gsm_sync_rtc_from_cclk(cclk_rsp)) {
        ESP_LOGI(GSM_TAG, "Daily 01:00 RTC sync done");
    } else {
        s_daily_rtc_retry_ms = now_ms + 60000U;
        ESP_LOGW(GSM_TAG, "Daily 01:00 RTC sync failed, retry in 60s");
    }
}

static bool gsm_bringup_module(void)
{
    char rsp[160];
    char detail[GSM_FLOW_DETAIL_MAX];

    gsm_flow_reset_steps();
    s_gsm_init_step = GSM_INIT_STEP_BOOT;

    /* 1. 开机上电 */
    gsm_flow_set_step(GSM_FLOW_BOOT, 1, "PWRKEY / 供电检测");
    if (ml353_init() != ESP_OK) {
        return gsm_step_fail(GSM_FLOW_BOOT, "ml353_init 失败");
    }
    if (ml353_start() != ESP_OK) {
        return gsm_step_fail(GSM_FLOW_BOOT, "AT 无应答 / PWRKEY 启动失败");
    }
    s_last_gen = ml353_get_generation();
    gsm_flow_set_step(GSM_FLOW_BOOT, 2, "模组已上电，AT 就绪");

    /* 2. AT 通信检测 */
    gsm_flow_set_step(GSM_FLOW_COMM_CHECK, 1, "AT / ATE0 / AT+CMEE=2");
    if (ml353_at("AT", rsp, sizeof(rsp), 1000) != ESP_OK) {
        return gsm_step_fail(GSM_FLOW_COMM_CHECK, "AT 通信检测超时");
    }
    gsm_flow_set_step(GSM_FLOW_COMM_CHECK, 2, "AT 应答 OK");

    /* 3. 选择 SIM 卡槽：已手动指定首选卡槽则直接使用；否则 AT+CPIN? 查 SIM1，不存在则切一次 SIM2 并驻留 */
    if (ml353_get_sim_pref() >= 0) {
        gsm_flow_set_step(GSM_FLOW_SIM_SELECT, 1,
                          ml353_get_sim_pref() == ML353_SIM_SLOT_SIM1 ? "手动首选：SIM1 外置插卡" : "手动首选：SIM2 贴片卡");
    } else {
        gsm_flow_set_step(GSM_FLOW_SIM_SELECT, 1, "AT+CPIN? 查 SIM1，不在则切 SIM2 驻留");
    }
    int sim_slot = ml353_get_sim_slot();
    if (sim_slot < 0) {
        sim_slot = ml353_auto_select_sim();
    }
    if (sim_slot < 0) {
        return gsm_step_fail(GSM_FLOW_SIM_SELECT, "SIM1 探测 / SIM2 切换均失败");
    }
    snprintf(detail, sizeof(detail), "已选 %s (USIM%d)",
             sim_slot == ML353_SIM_SLOT_SIM1 ? "SIM1 外置插卡" : "SIM2 贴片卡",
             sim_slot);
    gsm_flow_set_step(GSM_FLOW_SIM_SELECT, 2, detail);
    gsm_flow_sync_info();   /* 立即刷新快照 sim_slot，后续步骤失败时摘要也不会显示旧卡槽 */

    /* 4. SIM 卡就绪 */
    s_gsm_init_step = GSM_INIT_STEP_SIM;
    gsm_flow_set_step(GSM_FLOW_SIM_READY, 1, "AT+CPIN?");
    bool sim_ok = false;
    for (int i = 0; i < 10; i++) {
        if (ml353_sim_ready(&sim_ok, rsp, sizeof(rsp)) == ESP_OK && sim_ok) break;
        wdt_feed();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    if (!sim_ok) {
        snprintf(detail, sizeof(detail), "SIM%d CPIN 未就绪: %.32s", sim_slot + 1, rsp);
        return gsm_step_fail(GSM_FLOW_SIM_READY, detail);
    }
    gsm_flow_set_step(GSM_FLOW_SIM_READY, 2, "+CPIN: READY");

    /* 5. 读取 ICCID（OneMO ML353 指令为 AT*ICCID?，参考 SDK cm_sim.c） */
    gsm_flow_set_step(GSM_FLOW_ICCID, 1, "AT*ICCID?");
    s_gsm_ccid[0] = '\0';
    esp_err_t iccid_ret = ml353_at("AT*ICCID?", rsp, sizeof(rsp), 2000);
    if (iccid_ret == ESP_OK) {
        (void)gsm_parse_iccid(rsp, (char *)s_gsm_ccid, sizeof(s_gsm_ccid));
    }
    if (s_gsm_ccid[0] == '\0') {
        ESP_LOGW(GSM_TAG, "AT*ICCID? failed: ret=%s rsp=\"%s\"", esp_err_to_name(iccid_ret), rsp);
        snprintf(detail, sizeof(detail), "ICCID %s: %.36s", esp_err_to_name(iccid_ret), rsp);
        return gsm_step_fail(GSM_FLOW_ICCID, detail);
    }
    snprintf(detail, sizeof(detail), "ICCID %s", (const char *)s_gsm_ccid);
    gsm_flow_set_step(GSM_FLOW_ICCID, 2, detail);
    gsm_flow_sync_info();   /* 读取新卡 ICCID 后立即刷新快照，避免后续步骤失败时摘要仍显示旧卡 ICCID */

    /* 6. 协议栈状态：模组冷启动默认 CFUN=5，CFUN=1 需射频初始化（可能 >2s 才回 OK），未使能则补发并重试 */
    gsm_flow_set_step(GSM_FLOW_CFUN, 1, "AT+CFUN?");
    bool cfun_ok = false;
    for (int i = 0; i < 3; i++) {
        if (ml353_at("AT+CFUN?", rsp, sizeof(rsp), 2000) == ESP_OK && strstr(rsp, "+CFUN: 1") != NULL) {
            cfun_ok = true;
            break;
        }
        ESP_LOGW(GSM_TAG, "CFUN not enabled (rsp=%.32s), send AT+CFUN=1 (try %d)", rsp, i + 1);
        (void)ml353_at("AT+CFUN=1", rsp, sizeof(rsp), 8000);
        wdt_feed();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    if (!cfun_ok) {
        return gsm_step_fail(GSM_FLOW_CFUN, "CFUN 未使能（非 +CFUN: 1）");
    }
    gsm_flow_set_step(GSM_FLOW_CFUN, 2, "+CFUN: 1");

    /* 7. 网络注册 */
    s_gsm_init_step = GSM_INIT_STEP_CEREG;
    gsm_flow_set_step(GSM_FLOW_CEREG, 1, "AT+CEREG?");
    bool reg_ok = false;
    int reg_stat = 0;
    for (int i = 0; i < 20; i++) {
        if (ml353_get_registration(&reg_stat) == ESP_OK && (reg_stat == 1 || reg_stat == 5)) {
            reg_ok = true;
            break;
        }
        wdt_feed();
        vTaskDelay(pdMS_TO_TICKS(1500));
    }
    if (!reg_ok) {
        snprintf(detail, sizeof(detail), "注册超时（CEREG=%d）", reg_stat);
        return gsm_step_fail(GSM_FLOW_CEREG, detail);
    }
    snprintf(detail, sizeof(detail), "CEREG=%d（%s）", reg_stat,
             reg_stat == 1 ? "本地注册" : "漫游注册");
    gsm_flow_set_step(GSM_FLOW_CEREG, 2, detail);

    /* 8. 同步模组时间：解析 CCLK 时区偏移换算成北京时间后写入本机芯片 RTC */
    gsm_flow_set_step(GSM_FLOW_CCLK, 1, "AT+CCLK?");
    if (ml353_at("AT+CCLK?", rsp, sizeof(rsp), 2000) != ESP_OK) {
        return gsm_step_fail(GSM_FLOW_CCLK, "CCLK 查询失败");
    }
    if (gsm_sync_rtc_from_cclk(rsp)) {
        RTC_Time now_rtc;
        rtc_get_time(&now_rtc);
        snprintf(detail, sizeof(detail), "已同步RTC: %04d-%02d-%02d %02d:%02d:%02d",
                 now_rtc.year, now_rtc.month, now_rtc.day, now_rtc.hour, now_rtc.minute, now_rtc.second);
    } else {
        snprintf(detail, sizeof(detail), "CCLK未就绪: %.38s", rsp);
    }
    gsm_flow_set_step(GSM_FLOW_CCLK, 2, detail);

    /* 9. 查询 PDP 状态（OneMO ML353 使用标准 AT+CGACT?，无 MIPCALL 指令） */
    gsm_flow_set_step(GSM_FLOW_MIPCALL_CHECK, 1, "AT+CGACT?");
    if (ml353_at("AT+CGACT?", rsp, sizeof(rsp), 2000) != ESP_OK) {
        return gsm_step_fail(GSM_FLOW_MIPCALL_CHECK, "CGACT 查询失败");
    }
    snprintf(detail, sizeof(detail), "%.50s", rsp);
    gsm_flow_set_step(GSM_FLOW_MIPCALL_CHECK, 2, detail);

    /* 10. 激活 PDP */
    s_gsm_init_step = GSM_INIT_STEP_PDP;
    gsm_flow_set_step(GSM_FLOW_PDP_ACTIVATE, 1, "AT+CGDCONT / AT+CGACT=1,1");
    if (ml353_pdp_activate(15000) != ESP_OK) {
        return gsm_step_fail(GSM_FLOW_PDP_ACTIVATE, "PDP 激活失败（CGACT=1,1 未返回 OK）");
    }
    gsm_flow_set_step(GSM_FLOW_PDP_ACTIVATE, 2, "CGACT=1,1 成功");

    /* 11. 获取本地 IP */
    gsm_flow_set_step(GSM_FLOW_CGPADDR, 1, "AT+CGPADDR=1");
    {
        ml353_info_t info;
        ml353_get_info(&info);
        if (info.ip[0] == '\0') {
            return gsm_step_fail(GSM_FLOW_CGPADDR, "未获取到 PDP IP");
        }
        snprintf(detail, sizeof(detail), "IP %s", info.ip);
        gsm_flow_set_step(GSM_FLOW_CGPADDR, 2, detail);
    }

    /* 12. 模块型号 */
    gsm_flow_set_step(GSM_FLOW_MODEL, 1, "AT+CGMM");
    if (ml353_at("AT+CGMM", rsp, sizeof(rsp), 2000) == ESP_OK && rsp[0] != '\0') {
        snprintf(detail, sizeof(detail), "%.50s", rsp);
        gsm_flow_set_step(GSM_FLOW_MODEL, 2, detail);
    } else {
        return gsm_step_fail(GSM_FLOW_MODEL, "CGMM 查询失败");
    }

    /* 13. 模块 IMEI */
    gsm_flow_set_step(GSM_FLOW_IMEI, 1, "AT+CGSN");
    s_gsm_imei[0] = '\0';
    if (ml353_at("AT+CGSN", rsp, sizeof(rsp), 2000) == ESP_OK) {
        char tmp[24] = {0};
        if (gsm_extract_token(rsp, tmp, sizeof(tmp))) {
            snprintf((char *)s_gsm_imei, sizeof(s_gsm_imei), "%s", tmp);
        }
    }
    if (s_gsm_imei[0] == '\0') {
        return gsm_step_fail(GSM_FLOW_IMEI, "CGSN 查询失败");
    }
    snprintf(detail, sizeof(detail), "IMEI %s", (const char *)s_gsm_imei);
    gsm_flow_set_step(GSM_FLOW_IMEI, 2, detail);

    /* 14. 信号强度 */
    gsm_flow_set_step(GSM_FLOW_CSQ, 1, "AT+CSQ");
    if (ml353_get_signal(&s_gsm_csq, NULL) != ESP_OK) {
        s_gsm_csq = 99;
        return gsm_step_fail(GSM_FLOW_CSQ, "CSQ 查询失败");
    }
    snprintf(detail, sizeof(detail), "CSQ=%d（99 表示未知）", s_gsm_csq);
    gsm_flow_set_step(GSM_FLOW_CSQ, 2, detail);

    /* 15. 初始化完成 */
    s_gsm_init_step = GSM_INIT_STEP_READY;
    gsm_flow_sync_info();
    gsm_flow_set_step(GSM_FLOW_READY, 2, "4G 模组就绪");
    led_control_function(LD_GPRS, LD_ON);
    ESP_LOGI(GSM_TAG, "4G bringup ready (CSQ=%d, ICCID=%s)", s_gsm_csq, (const char *)s_gsm_ccid);
    return true;
}

/*******************************************************************************************************
*    函 数 名: gsm_task_function
*    功能说明: gsm_task_function（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void gsm_task_function(void)
{
    bool net_ready = false;
    bool rndis_was_up = false;

    gsm_flow_init();
    {
        /* 读取 Web 手动选择的 SIM 首选卡槽（NVS 持久化）；未设置(-1)时保持原自动选卡策略 */
        int8_t sim_pref = -1;
        save_read_sim_pref_function(&sim_pref);
        if (sim_pref != ML353_SIM_SLOT_SIM1 && sim_pref != ML353_SIM_SLOT_SIM2) {
            sim_pref = -1;
        }
        ml353_set_sim_pref((int)sim_pref);
        if (sim_pref >= 0) {
            ESP_LOGI(GSM_TAG, "SIM preference loaded from NVS: slot %d (%s)", (int)sim_pref,
                     sim_pref == ML353_SIM_SLOT_SIM1 ? "SIM1 external" : "SIM2 onboard");
        }
    }
    gsm_flow_set_step(GSM_FLOW_DISCONNECT_RESET, 1, "等待模组初始化");

    for (;;) {
        /* 手动切换 SIM 卡槽请求（Web 下发）：切卡、持久化首选卡槽并重新执行整轮 4G 初始化 */
        if (s_gsm_sim_switch != 0) {
            uint8_t req = s_gsm_sim_switch;
            s_gsm_sim_switch = 0;
            int target = (req == 1) ? ML353_SIM_SLOT_SIM1 : ML353_SIM_SLOT_SIM2;
            ESP_LOGI(GSM_TAG, "Manual SIM switch requested -> slot %d (%s)", target,
                     target == ML353_SIM_SLOT_SIM1 ? "SIM1 external USIM0" : "SIM2 onboard USIM1");
            gsm_flow_set_step(GSM_FLOW_SIM_SELECT, 1,
                              target == ML353_SIM_SLOT_SIM1 ? "手动切换至 SIM1 外置插卡" : "手动切换至 SIM2 贴片卡");
            rndis_was_up = false;
            (void)ml353_tcp_close(ML353_TCP_LINK_PLATFORM);
            s_gsm_tcp_status = 0;
            gsm_flow_set_tcp(false, NULL);
            update_gsm_delete();
            upload_gsm_delete();
            esp_err_t sw_ret = ml353_select_sim(target);
            if (sw_ret == ESP_OK) {
                ml353_set_sim_pref(target);
                (void)save_write_sim_pref_function((int8_t)target);
                s_gsm_ccid[0] = '\0';
                s_gsm_imei[0] = '\0';
                (void)ml353_rndis_reset_lease();
                ESP_LOGI(GSM_TAG, "Manual SIM switch to slot %d ok, re-init 4G flow", target);
            } else {
                ESP_LOGW(GSM_TAG, "Manual SIM switch to slot %d failed: %s", target, esp_err_to_name(sw_ret));
                gsm_step_fail(GSM_FLOW_SIM_SELECT, "手动切换 SIM 卡槽失败（AT*SELECTSIMSLOT 无应答）");
            }
            ml353_pdp_invalidate();
            s_gsm_net_reset = 0;
            net_ready = false;
            led_control_function(LD_GPRS, LD_OFF);
            continue;
        }

        if (!net_ready || s_gsm_module_reset) {
            rndis_was_up = false;
            (void)ml353_tcp_close(ML353_TCP_LINK_PLATFORM);
            s_gsm_tcp_status = 0;
            gsm_flow_set_tcp(false, NULL);
            update_gsm_delete();
            upload_gsm_delete();

            if (s_gsm_module_reset) {
                s_gsm_module_reset = 0;
                s_gsm_net_reset = 0;
                ml353_pdp_invalidate();
                s_gsm_init_step = GSM_INIT_STEP_BOOT;
                gsm_flow_set_step(GSM_FLOW_DISCONNECT_RESET, 1, "AT+CRESET / 硬件复位");
                (void)ml353_reset();
                s_last_gen = ml353_get_generation();
            } else if (s_gsm_net_reset) {
                s_gsm_net_reset = 0;
                ml353_pdp_invalidate();
                gsm_flow_set_step(GSM_FLOW_DISCONNECT_RESET, 1, "网络重拨");
            }

            led_control_function(LD_GPRS, LD_OFF);
            net_ready = gsm_bringup_module();
            if (!net_ready) {
                vTaskDelay(pdMS_TO_TICKS(3000));
            }
            continue;
        }

        /* 回收已完成的无线 OTA / 上传后台任务 */
        update_gsm_delete();
        upload_gsm_delete();

        /* 模组自重启（收到 +MATREADY 代数递增）检测 */
        uint32_t gen = ml353_get_generation();
        if (gen != s_last_gen) {
            char detail[GSM_FLOW_DETAIL_MAX];
            s_last_gen = gen;
            rndis_was_up = false;
            (void)ml353_tcp_close(ML353_TCP_LINK_PLATFORM);
            s_gsm_tcp_status = 0;
            gsm_flow_set_tcp(false, NULL);
            ml353_pdp_invalidate();
            snprintf(detail, sizeof(detail), "+MATREADY 模组自重启（gen=%lu）", (unsigned long)gen);
            gsm_flow_set_step(GSM_FLOW_DISCONNECT_RESET, 3, detail);
            net_ready = false;
            continue;
        }

        /* RNDIS 掉线监测：曾在线的 RNDIS 丢失 IP（模组重启/承载断开）需整轮重初始化 */
        bool rndis_up_now = ml353_rndis_is_up();
        if (rndis_was_up && !rndis_up_now) {
            rndis_was_up = false;
            (void)ml353_tcp_close(ML353_TCP_LINK_PLATFORM);
            s_gsm_tcp_status = 0;
            gsm_flow_set_tcp(false, NULL);
            ml353_pdp_invalidate();
            gsm_flow_set_step(GSM_FLOW_DISCONNECT_RESET, 3, "RNDIS 链路断开，重新初始化 4G 模组");
            net_ready = false;
            continue;
        }
        rndis_was_up = rndis_up_now;

        if (s_gsm_module_reset || s_gsm_net_reset) {
            continue; /* 下一轮顶部处理复位 */
        }

        /* 周期性刷新信号强度、注册状态与 SIM 信息（UART 常驻 AT 命令态，可随时查询） */
        if (((uint32_t)(esp_timer_get_time() / 1000) - s_last_info_refresh_ms) >= 5000U) {
            char detail[GSM_FLOW_DETAIL_MAX];
            ml353_info_t info;
            s_last_info_refresh_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (ml353_get_signal(&s_gsm_csq, NULL) != ESP_OK) s_gsm_csq = 99;
            if (s_gsm_ccid[0] == '\0' || s_gsm_imei[0] == '\0') gsm_refresh_sim_info();
            gsm_flow_sync_info();
            ml353_get_info(&info);
            snprintf(detail, sizeof(detail), "CSQ=%d，CEREG=%d", s_gsm_csq, info.cereg);
            gsm_flow_set_step(GSM_FLOW_CSQ, 2, detail);
            if (gsm_flow_get_current() == GSM_FLOW_CSQ) {
                gsm_flow_set_current(GSM_FLOW_READY);
            }
        }

        /* 每天 01:00（北京时间）自动从 4G 模组同步一次芯片 RTC */
        gsm_daily_rtc_sync_poll();

        if (app_get_network_mode() != SERVER_MODE_LWIP && s_gsm_tcp_cmd != 0) {
            gsm_tcp_control_function();
        } else if (s_gsm_tcp_status != 0) {
            (void)ml353_tcp_close(ML353_TCP_LINK_PLATFORM);
            s_gsm_tcp_status = 0;
            gsm_flow_set_tcp(false, NULL);
            gsm_flow_set_step(GSM_FLOW_DISCONNECT_RESET, 2, "传输模式切至有线，已关闭 4G TCP");
        }

        gsm_reset_task_function();

        if (update_get_mode_function() == UPDATE_MODE_GPRS) update_gsm_task_create();
        if (upload_get_mode_function() == UPLOAD_MODE_GPRS) upload_gsm_task_create();

        wdt_feed();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/*
*********************************************************************************************************
*    函 数 名: gsm_tcp_control_function
*    功能说明: 4G 平台 TCP 链路维护：断线重连外网服务器、读取下行数据喂 com_rx_feed、断链清理
*********************************************************************************************************
*/
void gsm_tcp_control_function(void)
{
    uint8_t rx_buf[1024];

    if (s_gsm_tcp_status == 0) {
        if ((int32_t)((uint32_t)(esp_timer_get_time() / 1000) - s_next_mip_open_ms) < 0) {
            vTaskDelay(pdMS_TO_TICKS(20));
            return;
        }
        struct remote_ip *remote = (struct remote_ip *)app_get_remote_network_function();
        if (remote == NULL || remote->outside_iporname[0] == '\0' || remote->outside_port == 0) {
            s_next_mip_open_ms = (uint32_t)(esp_timer_get_time() / 1000) + 5000U;
            return;
        }
        /* RNDIS 方案 UART 常驻 AT 命令态：PDP 未就绪时用 CGACT 兜底激活 */
        if (ml353_pdp_is_ready() == false && ml353_pdp_activate(10000) != ESP_OK) {
            s_next_mip_open_ms = (uint32_t)(esp_timer_get_time() / 1000) + 5000U;
            return;
        }
        (void)ml353_tcp_close(ML353_TCP_LINK_PLATFORM);
        {
            char detail[GSM_FLOW_DETAIL_MAX];
            snprintf(detail, sizeof(detail), "RNDIS 拨号 / TCP %.40s:%u",
                     (const char *)remote->outside_iporname, (unsigned)remote->outside_port);
            gsm_flow_set_step(GSM_FLOW_PLATFORM_CONNECT, 1, detail);
        }
        esp_err_t open_ret = ml353_tcp_open(ML353_TCP_LINK_PLATFORM, (const char *)remote->outside_iporname,
                                            (uint16_t)remote->outside_port, 20000);
        if (open_ret == ESP_OK) {
            char detail[GSM_FLOW_DETAIL_MAX];
            s_gsm_tcp_status = 1;
            snprintf(detail, sizeof(detail), "已连接 %.40s:%u",
                     (const char *)remote->outside_iporname, (unsigned)remote->outside_port);
            gsm_flow_set_step(GSM_FLOW_PLATFORM_CONNECT, 2, detail);
            gsm_flow_sync_info();
            gsm_flow_set_tcp(true, detail);
            gsm_flow_set_step(GSM_FLOW_DATA_TRANSFER, 2, "TCP 长连接在线，等待平台数据");
            led_control_function(LD_GPRS, LD_FLICKER);
            app_send_once_heart_infor();
            update_status_detection();
        } else {
            char detail[GSM_FLOW_DETAIL_MAX];
            s_gsm_tcp_status = 0;
            gsm_flow_set_tcp(false, NULL);
            snprintf(detail, sizeof(detail), "TCP 连接失败(%s)，5s 后重连", esp_err_to_name(open_ret));
            gsm_step_fail(GSM_FLOW_PLATFORM_CONNECT, detail);
            s_next_mip_open_ms = (uint32_t)(esp_timer_get_time() / 1000) + 5000U;
        }
        return;
    }

    /* 已连接：收取平台下行数据 */
    int n = ml353_tcp_read(ML353_TCP_LINK_PLATFORM, rx_buf, sizeof(rx_buf), 20);
    if (n > 0) {
        char detail[GSM_FLOW_DETAIL_MAX];
        com_rx_feed(COM_CH_GSM, rx_buf, (uint16_t)n);
        snprintf(detail, sizeof(detail), "平台下行 %d 字节（RNDIS socket）", n);
        gsm_flow_set_step(GSM_FLOW_DATA_TRANSFER, 2, detail);
    }
    if (ml353_tcp_is_disconnected(ML353_TCP_LINK_PLATFORM)) {
        (void)ml353_tcp_close(ML353_TCP_LINK_PLATFORM);
        s_gsm_tcp_status = 0;
        gsm_flow_set_tcp(false, NULL);
        gsm_flow_set_step(GSM_FLOW_DISCONNECT_RESET, 2, "平台 TCP 断链，2s 后重连");
        led_control_function(LD_GPRS, LD_ON);
        s_next_mip_open_ms = (uint32_t)(esp_timer_get_time() / 1000) + 2000U;
    }
}

/*******************************************************************************************************
*    函 数 名: gsm_reset_task_function
*    功能说明: gsm_reset_task_function（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void gsm_reset_task_function(void)
{
    if (s_gsm_net_reset) {
        (void)ml353_tcp_close(ML353_TCP_LINK_PLATFORM);
        s_gsm_tcp_status = 0;
        ml353_pdp_invalidate();
        s_gsm_net_reset = 0;
        s_next_mip_open_ms = (uint32_t)(esp_timer_get_time() / 1000) + 1000U;
    }
}

/*
*********************************************************************************************************
*    函 数 名: gsm_send_tcp_data
*    功能说明: 将一帧数据经 4G 平台 TCP(link 0) 发出；由 send_task 上下文调用
*********************************************************************************************************
*/
void gsm_send_tcp_data(uint8_t *data, uint16_t size)
{
    if (data == NULL || size == 0) {
        app_set_send_result_function(SR_SEND_ERROR);
        return;
    }
    if (s_gsm_tcp_status != 1) {
        app_set_send_result_function(SR_SEND_ERROR);
        return;
    }
    if (ml353_tcp_send(ML353_TCP_LINK_PLATFORM, data, (size_t)size) == ESP_OK) {
        char detail[GSM_FLOW_DETAIL_MAX];
        snprintf(detail, sizeof(detail), "平台上行 %u 字节（socket send 成功）", (unsigned)size);
        gsm_flow_set_step(GSM_FLOW_DATA_TRANSFER, 2, detail);
        led_control_function(LD_GPRS, LD_FLICKER);
        app_set_send_result_function(SR_SENT);
    } else {
        (void)ml353_tcp_close(ML353_TCP_LINK_PLATFORM);
        s_gsm_tcp_status = 0;
        gsm_flow_set_tcp(false, NULL);
        gsm_step_fail(GSM_FLOW_DATA_TRANSFER, "socket 发送失败，已断开重连");
        led_control_function(LD_GPRS, LD_ON);
        s_next_mip_open_ms = (uint32_t)(esp_timer_get_time() / 1000) + 1000U;
        app_set_send_result_function(SR_SEND_ERROR);
    }
}

/*******************************************************************************************************
*    函 数 名: gsm_set_tcp_cmd
*    功能说明: gsm_set_tcp_cmd（业务接口实现）
*    形    参: cmd
*    返 回 值: void
*******************************************************************************************************/
void gsm_set_tcp_cmd(uint8_t cmd)
{
    s_gsm_tcp_cmd = cmd;
}

/*******************************************************************************************************
*    函 数 名: gsm_set_network_reset_function
*    功能说明: gsm_set_network_reset_function（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void gsm_set_network_reset_function(void)
{
    s_gsm_net_reset = 1;
}

/*******************************************************************************************************
*    函 数 名: gsm_set_module_reset_function
*    功能说明: gsm_set_module_reset_function（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void gsm_set_module_reset_function(void)
{
    s_gsm_module_reset = 1;
}

/*******************************************************************************************************
*    函 数 名: gsm_request_sim_switch
*    功能说明: 请求手动切换 SIM 卡槽（由 gsm 任务异步执行切卡、持久化首选卡槽并重新初始化 4G 流程）
*    形    参: slot : 0=SIM1 外置插卡（USIM0），1=SIM2 贴片卡（USIM1）
*    返 回 值: void
*******************************************************************************************************/
void gsm_request_sim_switch(int slot)
{
    if (slot == ML353_SIM_SLOT_SIM1) {
        s_gsm_sim_switch = 1;
    } else if (slot == ML353_SIM_SLOT_SIM2) {
        s_gsm_sim_switch = 2;
    }
}

/*******************************************************************************************************
*    函 数 名: gsm_task_timer_function
*    功能说明: gsm_task_timer_function（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
/*******************************************************************************************************
*    函 数 名: gsm_gst_init_status_function
*    功能说明: gsm_gst_init_status_function（业务接口实现）
*    形    参: sel
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t gsm_gst_init_status_function(uint8_t sel)
{
    switch (sel) {
        case 0: return (uint8_t)gprs_get_csq_function();
        case 1: return s_gsm_init_step;
        default: return 0;
    }
}

/*******************************************************************************************************
*    函 数 名: gsm_gst_run_status_function
*    功能说明: gsm_gst_run_status_function（业务接口实现）
*    形    参: buff、sel
*    返 回 值: void
*******************************************************************************************************/
void gsm_gst_run_status_function(char *buff, uint8_t sel)
{
    if (buff == NULL) return;
    switch (sel) {
        case 0:
            sprintf(buff, "%d", (int)gprs_get_csq_function());
            break;
        case 1:
            snprintf(buff, 64, "%s", gsm_flow_step_name((gsm_flow_step_t)gsm_flow_get_current()));
            break;
        default:
            buff[0] = '\0';
            break;
    }
}

/*******************************************************************************************************
*    函 数 名: gsm_data_send_function
*    功能说明: gsm_data_send_function（业务接口实现）
*    形    参: buff、len
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t gsm_data_send_function(uint8_t *buff, uint16_t len)
{
    if (buff == NULL || len == 0) return 0;
    return (ml353_tcp_send(ML353_TCP_LINK_PLATFORM, buff, len) == ESP_OK) ? 1U : 0U;
}

uint8_t *gsm_get_sim_ccid_function(void)
{
    return s_gsm_ccid;
}

/*******************************************************************************************************
*    函 数 名: gsm_get_network_connect_status_function
*    功能说明: gsm_get_network_connect_status_function（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t gsm_get_network_connect_status_function(void)
{
    return s_gsm_tcp_status;
}

/*******************************************************************************************************
*    函 数 名: gsm_network_status_check
*    功能说明: gsm_network_status_check（业务接口实现）
*    形    参: 无
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t gsm_network_status_check(void)
{
    int stat = 0;
    if (ml353_get_registration(&stat) == ESP_OK && (stat == 1 || stat == 5)) return 0;
    return -1;
}

/*******************************************************************************************************
*    函 数 名: gsm_get_log_function
*    功能说明: gsm_get_log_function（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void gsm_get_log_function(void)
{
    gsm_flow_snapshot_t snap;
    gsm_flow_get_snapshot(&snap);
    ESP_LOGI(GSM_TAG, "4G AT log: seq=%lu, urc=%lu, reset=%lu, last_err=%s",
             (unsigned long)snap.at_seq, (unsigned long)snap.urc_count,
             (unsigned long)snap.reset_count, snap.last_error);
    uint8_t start = (snap.at_log_count == GSM_FLOW_AT_LOG_MAX)
                    ? (uint8_t)((snap.at_seq + 1U) % GSM_FLOW_AT_LOG_MAX) : 0U;
    for (uint8_t i = 0; i < snap.at_log_count; ++i) {
        const gsm_flow_at_log_t *e = &snap.at_log[(start + i) % GSM_FLOW_AT_LOG_MAX];
        ESP_LOGI(GSM_TAG, "  #%lu +%lums [%u] %s -> %s",
                 (unsigned long)e->seq, (unsigned long)e->time_ms,
                 (unsigned)e->result, e->cmd, e->rsp);
    }
}

/*******************************************************************************************************
*    函 数 名: gprs_get_csq_function
*    功能说明: gprs_get_csq_function（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t gprs_get_csq_function(void)
{
    return (uint8_t)s_gsm_csq;
}

uint8_t *gprs_get_imei_function(void)
{
    return s_gsm_imei;
}

/******************************************  (END OF FILE)  **********************************************/
