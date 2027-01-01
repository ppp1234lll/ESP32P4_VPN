/*
*********************************************************************************************************
*    函 数 名: OTA 升级核心与有线/4G HTTP 传输调度
*    功能说明: update.c（合并参考工程 update.c / update_lwip.c / update_gsm.c 并适配 ESP32-P4）
*    形    参: V2.0
*    返 回 值: 升级参数管理、NVS 升级结果持久化、流式直写 OTA 会话、统一后台升级任务（自清理、可重入）
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh    参考工程初始版本
*        V1.3    2026-12-26   --       移植 ESP32-P4：合并 update/update_lwip/update_gsm；
*                                      LWIP 改 BSD socket，GPRS 改 ml353 MIP(AT Socket) link 1，
*                                      固件直接经 esp_ota_write 写入内部 OTA 分区并重启切换
*        V1.4   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*        V1.5   2026-12-29   --       4G 通道改走 PPP+socket：ml353 处于 PPP 数据态时 UART 不可发 AT，
*                                     跳过 CGACT 兜底激活直接由 ml353_tcp_open 复用在线 PPP 建链
*        V1.6   2026-12-29   --       有线/4G HTTP 传输统一改为 esp_http_client，移除手写 BSD socket
*                                     与 MIP socket 传输层，4G 通道通过 PPP 网卡绑定选路
*        V1.7   2026-12-31   --       移除 tasks/port 兼容层：OTA 直写钩子由 ota_port_* 改名为 update_ota_*
*                                     并统一在 update.h 声明（供 update_http.c 调用）
*        V1.8   2026-12-31   --       删除无操作空函数 http_update_close_connect_by_lwip/gprs 及其调用
*                                     （esp_http_client 每次请求独立管理连接，原函数体为空注释）
*        V2.0   2027-01-01   --       修复 OTA 链路断点：原任务创建/回收函数无人调用导致模式设置后从不执行，
*                                     且任务结束自挂起泄漏句柄无法二次升级；现改为统一后台 worker 自清理并
*                                     由 update_start_* / update_set_update_mode 直接拉起；新增流式直写会话
*                                     （供 Web 上传标准 Demo.bin）与 HTTP URL 拉取 Demo.bin；4G 通道对齐
*                                     RNDIS 网卡绑定；修复同版本误下载、失败标记被立即清除问题
*        V2.1    2027-01-01   --       修复 update_lwip_delete/update_gsm_delete 被 eth/gsm 周期回收循环误当取消入口
                                     导致升级一启动就被反复置 s_cancel_req：改为空操作（worker 自删自清）；空闲时
                                     ota 0 不再残留取消标志；取消日志去重防刷屏
*********************************************************************************************************
*/
#include "main.h"
#include "update.h"
#include "update_http.h"
#include "bsp_wdt.h"
#include "ml353.h"
#include "ml353_rndis.h"
#include "lwip/ip4_addr.h"
#include <limits.h>

#define TAG_UPDATE              "update_ota"
#define UPDATE_WORKER_STK       (8192U)     /* 内部 RAM 栈：Flash 擦写期间 cache 关闭，严禁放 PSRAM */
#define UPDATE_WORKER_PRIO      (9U)
#define UPDATE_OTA_PROGRESS_LOG_STEP (128U) /* CRC 模式每 128 块打印一次进度，避免 1700 块刷屏 */

static portMUX_TYPE s_lock_init_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_ota_lock = NULL;     /* 保护 esp_ota 会话句柄、目标分区指针与启动互斥检查 */
static portMUX_TYPE s_prog_mux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_task_mux = portMUX_INITIALIZER_UNLOCKED;

static update_param_t sg_updateparam_t =
{
    .mode = UPDATE_MODE_NULL,
    .ip = {DEFALUT_OTA_IP0, DEFALUT_OTA_IP1, DEFALUT_OTA_IP2, DEFALUT_OTA_IP3},
    .port = DEFALUT_OTA_PORT,
};

static update_progress_t s_progress = {0};
static bool s_progress_inited = false;

/* ---------------- OTA 会话状态（均在 s_ota_lock 下访问，回调外只读标量） ---------------- */
static esp_ota_handle_t s_ota_handle = 0;
static const esp_partition_t *s_ota_part = NULL;
static uint32_t s_ota_written = 0;
static size_t s_ota_expected = 0;
static bool s_stream_via_rndis = false;

static TaskHandle_t s_worker_task = NULL;
static char s_ota_url[256] = {0};
static bool s_url_via_rndis = false;
static volatile bool s_cancel_req = false;

static void update_worker_task(void *pvParameters);

/*
*********************************************************************************************************
*    函 数 名: update_lock_get
*    功能说明: 惰性创建 OTA 会话互斥锁（支持 shell 在 start_task 完成前提前调用）
*********************************************************************************************************
*/
static SemaphoreHandle_t update_lock_get(void)
{
    if (s_ota_lock != NULL) return s_ota_lock;
    portENTER_CRITICAL(&s_lock_init_mux);
    if (s_ota_lock == NULL) { s_ota_lock = xSemaphoreCreateMutex(); }
    portEXIT_CRITICAL(&s_lock_init_mux);
    return s_ota_lock;
}

static bool update_lock_take(void)
{
    SemaphoreHandle_t l = update_lock_get();
    if (l == NULL) return false;
    return (xSemaphoreTake(l, pdMS_TO_TICKS(30000)) == pdTRUE);
}

static void update_lock_give(void)
{
    if (s_ota_lock != NULL) xSemaphoreGive(s_ota_lock);
}

/*
*********************************************************************************************************
*    函 数 名: update_progress_set_locked
*    功能说明: 更新进度快照字段（短临界区拷贝，GET /api/ota 读取不会被 Flash 擦写互斥锁阻塞）
*********************************************************************************************************
*/
static void update_progress_fill(uint8_t state, uint8_t mode, bool via_rndis,
                                 uint8_t err_code, const char *msg)
{
    portENTER_CRITICAL(&s_prog_mux);
    if (!s_progress_inited) { memset(&s_progress, 0, sizeof(s_progress)); s_progress_inited = true; }
    s_progress.state = state;
    s_progress.mode = mode;
    s_progress.channel_rndis = via_rndis ? 1U : 0U;
    s_progress.error_code = err_code;
    if (state != UPDATE_RUN_RUNNING) { s_progress.percent = (state == UPDATE_RUN_SUCCESS) ? 100U : s_progress.percent; }
    if (msg != NULL)
    {
        size_t n = strlen(msg);
        if (n >= sizeof(s_progress.message)) n = sizeof(s_progress.message) - 1;
        memcpy(s_progress.message, msg, n);
        s_progress.message[n] = '\0';
    }
    portEXIT_CRITICAL(&s_prog_mux);
}

/*
*********************************************************************************************************
*    函 数 名: update_ota_report_error
*    功能说明: 记录 OTA 失败原因到实时进度快照（后续 update_ota_abort 不覆盖该具体原因）
*    形    参: err_code UPDATE_ERR_*；msg 简短说明
*********************************************************************************************************
*/
void update_ota_report_error(uint8_t err_code, const char *msg)
{
    update_progress_fill(UPDATE_RUN_FAILED, sg_updateparam_t.mode,
                         s_stream_via_rndis, err_code, msg);
}

void update_get_progress(update_progress_t *out)
{
    if (out == NULL) return;
    portENTER_CRITICAL(&s_prog_mux);
    if (!s_progress_inited)
    {
        memset(&s_progress, 0, sizeof(s_progress));
        s_progress.state = UPDATE_RUN_IDLE;
        snprintf(s_progress.message, sizeof(s_progress.message), "idle");
        s_progress_inited = true;
    }
    memcpy(out, &s_progress, sizeof(*out));
    portEXIT_CRITICAL(&s_prog_mux);
}

void update_init(void)
{
    (void)update_lock_get();
    update_progress_t snap;
    update_get_progress(&snap);
#ifdef CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    /* 若开启应用回滚，固件已跑到本地 Web 启动成功视为基本自检通过，取消回滚标记 */
    esp_err_t r = esp_ota_mark_app_valid_cancel_rollback();
    if (r != ESP_OK) { ESP_LOGW(TAG_UPDATE, "mark_app_valid failed: %s", esp_err_to_name(r)); }
#endif
}

/*
*********************************************************************************************************
*    函 数 名: update_ota_abort
*    功能说明: 中止未完成的 OTA 写会话并释放句柄状态；不触碰当前运行分区的 otadata 启动项
*********************************************************************************************************
*/
void update_ota_abort(void)
{
    if (!update_lock_take())
    {
        update_progress_fill(UPDATE_RUN_FAILED, sg_updateparam_t.mode, s_stream_via_rndis,
                             UPDATE_ERR_INTERNAL, "ota lock timeout on abort");
        return;
    }
    if (s_ota_handle != 0)
    {
        (void)esp_ota_abort(s_ota_handle);
        s_ota_handle = 0;
    }
    s_ota_part = NULL;
    s_ota_written = 0;
    s_ota_expected = 0;
    if (sg_updateparam_t.mode == UPDATE_MODE_LOCAL) { sg_updateparam_t.mode = UPDATE_MODE_NULL; }
    update_lock_give();

    update_progress_t snap;
    update_get_progress(&snap);
    if (snap.state == UPDATE_RUN_RUNNING)
    {
        uint8_t code = update_ota_is_cancelled() ? UPDATE_ERR_CANCEL : UPDATE_ERR_INTERNAL;
        update_progress_fill(UPDATE_RUN_FAILED, snap.mode, snap.channel_rndis != 0, code,
                             code == UPDATE_ERR_CANCEL ? "cancelled" : "aborted");
    }
}

/*
*********************************************************************************************************
*    函 数 名: update_ota_begin_stream
*    功能说明: 开启一个顺序流式 OTA 写会话，写入 esp_ota_get_next_update_partition(NULL)
*    形    参: expected_size 预期字节数（0 表示未知，只擦写过程中需要的扇区）；mode UPDATE_MODE_*；via_rndis 通道
*    返 回 值: ESP_OK 成功；ESP_ERR_INVALID_STATE 已有会话或后台任务运行中；ESP_ERR_INVALID_SIZE 超分区大小
*********************************************************************************************************
*/
esp_err_t update_ota_begin_stream(size_t expected_size, uint8_t mode, bool via_rndis)
{
    if (!update_lock_take()) return ESP_ERR_TIMEOUT;

    if (s_ota_handle != 0)
    {
        update_lock_give();
        return ESP_ERR_INVALID_STATE;
    }
    /* 本地上传由 httpd 任务发起，必须确认没有后台 OTA worker 或残留模式在跑 */
    if (mode == UPDATE_MODE_LOCAL &&
        (s_worker_task != NULL || sg_updateparam_t.mode != UPDATE_MODE_NULL ||
         upload_get_mode_function() != UPLOAD_MODE_NULL))
    {
        update_lock_give();
        return ESP_ERR_INVALID_STATE;
    }
    if (upload_get_mode_function() != UPLOAD_MODE_NULL)
    {
        update_lock_give();
        return ESP_ERR_INVALID_STATE;
    }

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (part == NULL)
    {
        update_lock_give();
        update_progress_fill(UPDATE_RUN_FAILED, mode, via_rndis, UPDATE_ERR_INTERNAL, "no OTA partition");
        return ESP_ERR_NOT_FOUND;
    }
    if (expected_size > 0 && expected_size > part->size)
    {
        update_lock_give();
        update_progress_fill(UPDATE_RUN_FAILED, mode, via_rndis, UPDATE_ERR_SIZE, "image exceeds OTA partition");
        ESP_LOGE(TAG_UPDATE, "image %u > partition %s size %lu",
                 (unsigned)expected_size, part->label, (unsigned long)part->size);
        return ESP_ERR_INVALID_SIZE;
    }

    esp_ota_handle_t h = 0;
    size_t erase_size = (expected_size > 0) ? expected_size : OTA_SIZE_UNKNOWN;
    esp_err_t er = esp_ota_begin(part, erase_size, &h);
    if (er != ESP_OK)
    {
        update_lock_give();
        ESP_LOGE(TAG_UPDATE, "esp_ota_begin(%s) failed: %s", part->label, esp_err_to_name(er));
        update_progress_fill(UPDATE_RUN_FAILED, mode, via_rndis, UPDATE_ERR_WRITE, "esp_ota_begin failed");
        return er;
    }

    s_ota_handle = h;
    s_ota_part = part;
    s_ota_written = 0;
    s_ota_expected = expected_size;
    s_stream_via_rndis = via_rndis;
    sg_updateparam_t.mode = mode;
    s_cancel_req = false;       /* 新流式会话复位取消标志（本地上传取消不经 worker 自清） */

    portENTER_CRITICAL(&s_prog_mux);
    s_progress.mode = mode;
    s_progress.state = UPDATE_RUN_RUNNING;
    s_progress.channel_rndis = via_rndis ? 1U : 0U;
    s_progress.error_code = UPDATE_ERR_NONE;
    s_progress.written_bytes = 0;
    s_progress.total_bytes = (uint32_t)expected_size;
    s_progress.percent = 0;
    memcpy(s_progress.message, "writing", 7);
    s_progress.message[7] = '\0';
    portEXIT_CRITICAL(&s_prog_mux);

    update_lock_give();
    ESP_LOGI(TAG_UPDATE, "OTA begin -> target %s (addr 0x%06lx, size %u)",
             part->label, (unsigned long)part->address, (unsigned)expected_size);
    return ESP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: update_ota_write_stream
*    功能说明: 顺序写入固件数据；首字节强制校验 ESP 镜像魔数 0xE9，防止误传 ZIP/HEX/配置文件变砖
*    形    参: data 数据指针；len 字节数
*    返 回 值: ESP_OK 成功；其它失败并已安全中止会话（旧固件仍可正常启动）
*********************************************************************************************************
*/
esp_err_t update_ota_write_stream(const uint8_t *data, size_t len)
{
    if (data == NULL || len == 0) return ESP_ERR_INVALID_ARG;

    /* 取消请求先在块边界触发安全中止，避免加锁重入 */
    if (update_ota_is_cancelled())
    {
        update_ota_report_error(UPDATE_ERR_CANCEL, "cancelled");
        update_ota_abort();
        return ESP_ERR_INVALID_STATE;
    }

    if (!update_lock_take()) return ESP_ERR_TIMEOUT;
    if (s_ota_handle == 0 || s_ota_part == NULL)
    {
        update_lock_give();
        return ESP_ERR_INVALID_STATE;
    }

    if (s_ota_written + (uint64_t)len > s_ota_part->size ||
        (s_ota_expected > 0 && s_ota_written + (uint64_t)len > s_ota_expected))
    {
        update_lock_give();
        update_ota_report_error(UPDATE_ERR_SIZE, "image exceeds partition/expected size");
        update_ota_abort();
        return ESP_ERR_INVALID_SIZE;
    }

    if (s_ota_written == 0 && data[0] != ESP_IMAGE_HEADER_MAGIC)
    {
        update_lock_give();
        update_ota_report_error(UPDATE_ERR_FORMAT, "bad image magic (expect 0xE9 Demo.bin)");
        ESP_LOGE(TAG_UPDATE, "first byte 0x%02x != 0xE9, reject non-app image", data[0]);
        update_ota_abort();
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t er = esp_ota_write(s_ota_handle, data, len);
    if (er != ESP_OK)
    {
        update_lock_give();
        update_ota_report_error(UPDATE_ERR_WRITE, "esp_ota_write failed");
        update_ota_abort();
        return er;
    }

    s_ota_written += (uint32_t)len;
    uint32_t written = s_ota_written;
    portENTER_CRITICAL(&s_prog_mux);
    s_progress.written_bytes = written;
    if (s_progress.total_bytes > 0)
    {
        uint32_t pct = (uint32_t)((uint64_t)written * 100ULL / s_progress.total_bytes);
        s_progress.percent = (pct > 100U) ? 100U : (uint8_t)pct;
    }
    portEXIT_CRITICAL(&s_prog_mux);
    update_lock_give();
    return ESP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: update_ota_end_stream
*    功能说明: 结束写会话（esp_ota_end 内部校验镜像结构与 SHA256），可选切换启动分区并写 NVS 成功标记
*    形    参: set_boot true=设置 otadata 从新分区启动；false=仅写入并校验镜像（不切启动项）
*    返 回 值: ESP_OK 成功；失败时保持原启动分区不变
*********************************************************************************************************
*/
esp_err_t update_ota_end_stream(bool set_boot)
{
    if (!update_lock_take()) return ESP_ERR_TIMEOUT;
    if (s_ota_handle == 0 || s_ota_part == NULL)
    {
        update_lock_give();
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t er = esp_ota_end(s_ota_handle);
    s_ota_handle = 0;
    if (er != ESP_OK)
    {
        s_ota_part = NULL;
        s_ota_written = 0;
        s_ota_expected = 0;
        if (sg_updateparam_t.mode == UPDATE_MODE_LOCAL) { sg_updateparam_t.mode = UPDATE_MODE_NULL; }
        update_lock_give();
        update_ota_report_error(UPDATE_ERR_VERIFY, "esp_ota_end image verify failed");
        return er;
    }

    if (set_boot)
    {
        er = esp_ota_set_boot_partition(s_ota_part);
        if (er != ESP_OK)
        {
            s_ota_part = NULL;
            s_ota_written = 0;
            s_ota_expected = 0;
            if (sg_updateparam_t.mode == UPDATE_MODE_LOCAL) { sg_updateparam_t.mode = UPDATE_MODE_NULL; }
            update_lock_give();
            update_ota_report_error(UPDATE_ERR_VERIFY, "esp_ota_set_boot_partition failed");
            return er;
        }
    }

    uint32_t written_keep = s_ota_written;
    s_ota_part = NULL;
    s_ota_written = 0;
    s_ota_expected = 0;
    if (sg_updateparam_t.mode == UPDATE_MODE_LOCAL) { sg_updateparam_t.mode = UPDATE_MODE_NULL; }

    struct BOOT_UPDATE_PARAM p = {0};
    p.is_update = 0;
    p.section_size = 0;
    p.section_count = 0;
    p.update_status = UPDATE_SUCCESS;
    save_boot_ota_write_raw(&p);
    update_lock_give();

    portENTER_CRITICAL(&s_prog_mux);
    s_progress.state = UPDATE_RUN_SUCCESS;
    s_progress.error_code = UPDATE_ERR_NONE;
    s_progress.written_bytes = written_keep;
    if (s_progress.total_bytes == 0 || s_progress.total_bytes < written_keep)
    {
        s_progress.total_bytes = written_keep;
    }
    s_progress.percent = 100;
    const char *m = set_boot ? "ota ok, rebooting" : "ota ok (boot unchanged)";
    size_t ml = strlen(m);
    memcpy(s_progress.message, m, ml + 1);
    portEXIT_CRITICAL(&s_prog_mux);
    return ESP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: update_ota_write_chunk
*    功能说明: 兼容旧 crc.bin 1024+2 分块写入接口；首块自动开启流式会话并核对顺序偏移
*********************************************************************************************************
*/
int update_ota_write_chunk(const uint8_t *data, uint32_t section_index, uint32_t section_len)
{
    if (data == NULL || section_len == 0) return -1;

    if (s_ota_handle == 0)
    {
        if (section_index != 0) return -1;
        uint8_t m = sg_updateparam_t.mode;
        if (m == UPDATE_MODE_NULL) m = UPDATE_MODE_LWIP;
        if (update_ota_begin_stream(0, m, s_stream_via_rndis) != ESP_OK) return -1;
    }

    if (!update_lock_take()) return -1;
    if ((uint64_t)section_index * section_len != s_ota_written)
    {
        update_lock_give();
        update_ota_report_error(UPDATE_ERR_WRITE, "chunk offset mismatch");
        update_ota_abort();
        return -1;
    }
    update_lock_give();
    return (update_ota_write_stream(data, (size_t)section_len) == ESP_OK) ? 0 : -1;
}

/*
*********************************************************************************************************
*    函 数 名: update_ota_finish_and_reboot
*    功能说明: 结束 OTA 写会话、校验镜像、设置启动分区并保存成功标记后重启系统（失败也重启回旧分区）
*********************************************************************************************************
*/
void update_ota_finish_and_reboot(uint16_t section_total, uint16_t section_len)
{
    if (update_ota_end_stream(true) == ESP_OK)
    {
        struct BOOT_UPDATE_PARAM p = {0};
        p.is_update = 0;
        p.section_size = section_len;
        p.section_count = section_total;
        p.update_status = UPDATE_SUCCESS;
        save_boot_ota_write_raw(&p);
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
        for (;;) { vTaskDelay(1000); }
    }

    /* 校验或设置启动分区失败：记录失败并重启回旧分区，绝不切换 otadata */
    update_ota_report_error(UPDATE_ERR_VERIFY, "esp_ota_end/set_boot failed");
    http_update_failed();
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    for (;;) { vTaskDelay(1000); }
}

/* ======================== 更新参数与 Boot 参数存取 ======================== */

void update_status_detection(void)
{
    struct BOOT_UPDATE_PARAM boot_update_param = {0};
    update_read_boot_param(&boot_update_param);

    switch (boot_update_param.update_status)
    {
        case UPDATE_SUCCESS:
            app_report_reply_parameters_function(CONFIGURE_UPDATE_SYSTEM, 0x01);
            http_update_clear_param();
            break;
        case UPDATE_FAILED:
            app_report_reply_parameters_function(CONFIGURE_UPDATE_SYSTEM, 0x00);
            http_update_clear_param();
            break;
        default:
            break;
    }
}

void update_set_update_addr(void)
{
    struct update_addr *cfg = (struct update_addr *)app_get_http_ota_function();
    if (cfg == NULL) return;
    memcpy(sg_updateparam_t.ip, cfg->ip, 4);
    sg_updateparam_t.port = cfg->port;
}

void update_set_update_mode(uint8_t mode)
{
    if (mode == UPDATE_MODE_NULL)
    {
        /* 不直接清运行中模式导致并发再起任务，而是请求 worker 在块边界安全退出并自清 mode */
        if (update_is_busy()) { update_request_cancel(); }
        else { sg_updateparam_t.mode = UPDATE_MODE_NULL; s_cancel_req = false; }
        return;
    }
    if (mode == UPDATE_MODE_LWIP || mode == UPDATE_MODE_GPRS)
    {
        (void)update_start_server_ota(mode);
    }
}

uint8_t update_get_mode_function(void)
{
    return sg_updateparam_t.mode;
}

void *update_get_infor_data_function(void)
{
    return &sg_updateparam_t;
}

void update_read_boot_param(struct BOOT_UPDATE_PARAM *boot_update_param)
{
    if (boot_update_param == NULL) return;
    save_boot_ota_read_raw(boot_update_param);
}

void update_write_boot_param(struct BOOT_UPDATE_PARAM *boot_update_param)
{
    if (boot_update_param == NULL) return;
    save_boot_ota_write_raw(boot_update_param);
}

void update_request_cancel(void)
{
    if (!s_cancel_req) { ESP_LOGI(TAG_UPDATE, "OTA cancel requested"); }
    s_cancel_req = true;
}

bool update_ota_is_cancelled(void)
{
    return (s_cancel_req != 0);
}

bool update_is_busy(void)
{
    TaskHandle_t h;
    portENTER_CRITICAL(&s_task_mux);
    h = s_worker_task;
    portEXIT_CRITICAL(&s_task_mux);
    return (h != NULL || s_ota_handle != 0 || sg_updateparam_t.mode != UPDATE_MODE_NULL);
}

/* ======================== 后台统一 worker（自清理、不泄漏句柄） ======================== */

/*
*********************************************************************************************************
*    函 数 名: update_wait_4g_ready
*    功能说明: 确保 4G RNDIS 网卡已拨号并获取 IP（供 4G 通道 HTTP OTA 使用）
*    形    参: 无
*    返 回 值: ESP_OK 已就绪，其它失败
*********************************************************************************************************
*/
static esp_err_t update_wait_4g_ready(void)
{
    if (ml353_rndis_is_up()) return ESP_OK;
    return ml353_rndis_connect(15000);
}

/*
*********************************************************************************************************
*    函 数 名: update_run_server_crc_flow
*    功能说明: 执行传统服务器 OTA（GET /<HARD_NO_STR>/info.txt -> HEAD crc.bin -> Range 分块下载）
*    形    参: via_rndis false=有线 eth，true=4G RNDIS
*    返 回 值: 不返回的情况为成功重启；返回值表示流程已结束（成功无需重启或失败，由调用方统一收尾）
*********************************************************************************************************
*/
static void update_run_server_crc_flow(bool via_rndis)
{
    struct update_addr *param;
    ip_addr_t server_ipaddr;
    uint16_t server_port;
    int ret = -1;
    bool session_open = false;

    update_set_update_addr();
    param = (struct update_addr *)app_get_http_ota_function();
    if (param == NULL || param->port == 0 || param->port > 65535U)
    {
        update_ota_report_error(UPDATE_ERR_URL, "invalid OTA server IP/port");
        return;
    }

    led_control_function(via_rndis ? LD_GPRS : LD_LAN, LD_FLICKER);

    if (via_rndis)
    {
        if (update_wait_4g_ready() != ESP_OK)
        {
            update_ota_report_error(UPDATE_ERR_NET, "4G RNDIS connect failed");
            goto FLOW_END;
        }
    }
    else if (eth_get_network_cable_status() == 0)
    {
        update_ota_report_error(UPDATE_ERR_NET, "ETH cable disconnected");
        goto FLOW_END;
    }

    server_port = (uint16_t)param->port;
    server_ipaddr.u_addr.ip4.addr = PP_HTONL(LWIP_MAKEU32(param->ip[0], param->ip[1], param->ip[2], param->ip[3]));
    server_ipaddr.type = IPADDR_TYPE_V4;

    ret = http_update_get_info_txt(via_rndis, &server_ipaddr, server_port);
    if (ret == 0)
    {
        /* 服务器版本与本地一致：正常结束，不下载也不报升级失败 */
        ESP_LOGI(TAG_UPDATE, "OTA server version matches local (%s), skip", SOFT_NO_STR);
        http_update_clear_param();
        update_progress_fill(UPDATE_RUN_SUCCESS, sg_updateparam_t.mode, via_rndis,
                             UPDATE_ERR_NONE, "version already latest (no update)");
        goto FLOW_DONE_NO_FAIL;
    }
    if (ret != 1)
    {
        /* 具体原因已由 http_update_get_info_txt 写入进度快照 */
        goto FLOW_END;
    }

    if (http_update_get_crc_bin_file_size(via_rndis) < 0) { goto FLOW_END; }

    ESP_LOGI(TAG_UPDATE, "CRC OTA start: %u blocks x %u B, url http://%s:%u%s",
             (unsigned)sg_http_update_param.section_total, (unsigned)sg_http_update_param.section_len,
             sg_http_update_param.http_host, (unsigned)sg_http_update_param.http_port,
             sg_http_update_param.http_url);

    if (update_ota_begin_stream(0, sg_updateparam_t.mode, via_rndis) != ESP_OK)
    {
        goto FLOW_END;  /* begin_stream 已写入具体失败原因 */
    }
    session_open = true;
    sg_http_update_param.section_current = 0;

    uint32_t crc_err = 0, net_err = 0;
    while (sg_http_update_param.section_current < sg_http_update_param.section_total)
    {
        if (update_ota_is_cancelled())
        {
            update_ota_report_error(UPDATE_ERR_CANCEL, "cancelled");
            goto FLOW_END;
        }
        wdt_feed();

        /* 单块下载：ret==0 时内部已 section_current++；重试不会回到第 0 块 */
        ret = http_update_get_crc_bin_file_data(via_rndis);
        if (ret == 0)
        {
            crc_err = 0;
            net_err = 0;
            uint32_t cur = sg_http_update_param.section_current;
            if ((cur % UPDATE_OTA_PROGRESS_LOG_STEP) == 0U || cur == sg_http_update_param.section_total)
            {
                ESP_LOGI(TAG_UPDATE, "CRC OTA progress: %lu/%u blocks",
                         (unsigned long)cur, (unsigned)sg_http_update_param.section_total);
            }
            continue;
        }
        if (ret == 1)
        {
            crc_err++;
            ESP_LOGW(TAG_UPDATE, "CRC mismatch at block %u (retry %lu/10)",
                     (unsigned)sg_http_update_param.section_current, (unsigned long)crc_err);
            if (crc_err > 10U) { update_ota_report_error(UPDATE_ERR_CRC, "CRC retry > 10"); goto FLOW_END; }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (ret == -1)
        {
            net_err++;
            ESP_LOGW(TAG_UPDATE, "block HTTP retry at %u (%lu/10)",
                     (unsigned)sg_http_update_param.section_current, (unsigned long)net_err);
            if (net_err > 10U) { update_ota_report_error(UPDATE_ERR_NET, "block HTTP retry > 10"); goto FLOW_END; }
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        /* ret == -2 致命错误（非 206 或 Flash 写入失败，原因已写入进度快照） */
        goto FLOW_END;
    }

    (void)session_open;
    update_progress_fill(UPDATE_RUN_RUNNING, sg_updateparam_t.mode, via_rndis,
                         UPDATE_ERR_NONE, "verifying image");
    led_control_function(via_rndis ? LD_GPRS : LD_LAN, LD_OFF);
    http_update_success_reboot();  /* noreturn：成功后延时重启；若失败内部写 NVS 并重启回原分区 */

FLOW_END:
    led_control_function(via_rndis ? LD_GPRS : LD_LAN, LD_OFF);
    if (update_ota_is_cancelled())
    {
        update_ota_abort();
        http_update_clear_param();
        update_progress_fill(UPDATE_RUN_FAILED, sg_updateparam_t.mode, via_rndis,
                             UPDATE_ERR_CANCEL, "cancelled");
        return;
    }
    http_update_failed();   /* 内部 update_ota_abort 不会覆盖已写入的具体失败原因 */
    app_report_reply_parameters_function(CONFIGURE_UPDATE_SYSTEM, 0x00);
    return;

FLOW_DONE_NO_FAIL:
    led_control_function(via_rndis ? LD_GPRS : LD_LAN, LD_OFF);
    (void)session_open;
    return;
}

/*
*********************************************************************************************************
*    函 数 名: update_run_url_flow
*    功能说明: 执行 HTTP URL 直接拉取标准 Demo.bin（流式整包下载，不需要 Range/CRC 分包服务器）
*********************************************************************************************************
*/
static void update_run_url_flow(void)
{
    char url_copy[sizeof(s_ota_url)];
    bool via_rndis = s_url_via_rndis;

    memcpy(url_copy, s_ota_url, sizeof(url_copy));
    url_copy[sizeof(url_copy) - 1] = '\0';

    if (via_rndis)
    {
        led_control_function(LD_GPRS, LD_FLICKER);
        if (update_wait_4g_ready() != ESP_OK)
        {
            led_control_function(LD_GPRS, LD_OFF);
            update_ota_report_error(UPDATE_ERR_NET, "4G RNDIS connect failed");
            return;
        }
    }
    else
    {
        led_control_function(LD_LAN, LD_FLICKER);
    }

    int r = http_update_url_bin_download(url_copy, via_rndis);
    led_control_function(via_rndis ? LD_GPRS : LD_LAN, LD_OFF);

    if (r == 0)
    {
        ESP_LOGI(TAG_UPDATE, "URL OTA success, rebooting in 1.5s...");
        vTaskDelay(pdMS_TO_TICKS(1500));
        esp_restart();
        for (;;) { vTaskDelay(1000); }
        return;
    }

    /* 失败收尾：不写多余的平台误报当用户主动取消 */
    update_ota_abort();
    if (update_ota_is_cancelled())
    {
        http_update_clear_param();
        update_progress_fill(UPDATE_RUN_FAILED, UPDATE_MODE_URL, via_rndis,
                             UPDATE_ERR_CANCEL, "cancelled");
    }
    else
    {
        update_progress_t snap;
        update_get_progress(&snap);
        if (snap.state != UPDATE_RUN_FAILED)
        {
            update_ota_report_error(UPDATE_ERR_INTERNAL, "URL OTA failed");
        }
        http_update_failed();
        app_report_reply_parameters_function(CONFIGURE_UPDATE_SYSTEM, 0x00);
    }
}

/*
*********************************************************************************************************
*    函 数 名: update_worker_task
*    功能说明: 统一 OTA 后台任务体；结束时自清 mode 与任务句柄并 vTaskDelete(NULL)，保证可无限次再次升级
*********************************************************************************************************
*/
static void update_worker_task(void *pvParameters)
{
    uint8_t mode = (uint8_t)(uintptr_t)pvParameters;

    if (mode == UPDATE_MODE_LWIP) { update_run_server_crc_flow(false); }
    else if (mode == UPDATE_MODE_GPRS) { update_run_server_crc_flow(true); }
    else if (mode == UPDATE_MODE_URL) { update_run_url_flow(); }

    /* 统一退出清理：先拿会话锁防止与新发起请求交错 */
    (void)update_lock_take();
    portENTER_CRITICAL(&s_task_mux);
    s_worker_task = NULL;
    portEXIT_CRITICAL(&s_task_mux);
    sg_updateparam_t.mode = UPDATE_MODE_NULL;
    s_cancel_req = false;
    update_lock_give();

    vTaskDelete(NULL);
    for (;;) { vTaskDelay(pdMS_TO_TICKS(1000)); }
}

/*
*********************************************************************************************************
*    函 数 名: update_start_worker
*    功能说明: 互斥创建 OTA 后台任务（s_ota_lock 内检查并占用 mode，杜绝多入口并发双启动）
*********************************************************************************************************
*/
static esp_err_t update_start_worker(uint8_t mode, const char *url, bool via_rndis)
{
    update_init();
    if (!update_lock_take()) return ESP_ERR_TIMEOUT;

    if (s_worker_task != NULL || s_ota_handle != 0 ||
        sg_updateparam_t.mode != UPDATE_MODE_NULL ||
        upload_get_mode_function() != UPLOAD_MODE_NULL)
    {
        update_lock_give();
        ESP_LOGW(TAG_UPDATE, "OTA start rejected: busy (mode=%u, upload=%u)",
                 (unsigned)sg_updateparam_t.mode, (unsigned)upload_get_mode_function());
        return ESP_ERR_INVALID_STATE;
    }

    s_url_via_rndis = via_rndis;
    s_stream_via_rndis = via_rndis;
    s_cancel_req = false;
    s_ota_url[0] = '\0';
    if (url != NULL)
    {
        size_t n = strlen(url);
        if (n >= sizeof(s_ota_url))
        {
            update_lock_give();
            return ESP_ERR_INVALID_ARG;
        }
        memcpy(s_ota_url, url, n + 1);
    }

    sg_updateparam_t.mode = mode;

    portENTER_CRITICAL(&s_prog_mux);
    memset(&s_progress, 0, sizeof(s_progress));
    s_progress_inited = true;
    s_progress.mode = mode;
    s_progress.state = UPDATE_RUN_RUNNING;
    s_progress.channel_rndis = via_rndis ? 1U : 0U;
    s_progress.error_code = UPDATE_ERR_NONE;
    memcpy(s_progress.message, "starting", 8);
    s_progress.message[8] = '\0';
    portEXIT_CRITICAL(&s_prog_mux);

    TaskHandle_t h = NULL;
    BaseType_t ok = xTaskCreate(update_worker_task, "ota_worker", UPDATE_WORKER_STK,
                                (void *)(uintptr_t)mode, UPDATE_WORKER_PRIO, &h);
    if (ok != pdPASS)
    {
        sg_updateparam_t.mode = UPDATE_MODE_NULL;
        update_lock_give();
        update_ota_report_error(UPDATE_ERR_INTERNAL, "create ota task failed");
        return ESP_ERR_NO_MEM;
    }

    portENTER_CRITICAL(&s_task_mux);
    s_worker_task = h;
    portEXIT_CRITICAL(&s_task_mux);
    update_lock_give();

    ESP_LOGI(TAG_UPDATE, "OTA worker started, mode=%u via_rndis=%d", (unsigned)mode, via_rndis ? 1 : 0);
    return ESP_OK;
}

esp_err_t update_start_server_ota(uint8_t mode)
{
    if (mode != UPDATE_MODE_LWIP && mode != UPDATE_MODE_GPRS) return ESP_ERR_INVALID_ARG;
    if (mode == UPDATE_MODE_GPRS)
    {
        if (gsm_get_network_connect_status_function() == 0 && !ml353_rndis_is_up())
        {
            ESP_LOGW(TAG_UPDATE, "GPRS OTA rejected: 4G network not connected");
            return ESP_ERR_INVALID_STATE;
        }
    }
    else if (eth_get_network_cable_status() == 0)
    {
        ESP_LOGW(TAG_UPDATE, "LWIP OTA rejected: ETH cable disconnected");
        return ESP_ERR_INVALID_STATE;
    }
    return update_start_worker(mode, NULL, mode == UPDATE_MODE_GPRS);
}

esp_err_t update_start_url_ota(const char *url, bool via_rndis)
{
    if (url == NULL || strncmp(url, "http://", 7) != 0)
    {
        return ESP_ERR_INVALID_ARG;
    }
    size_t n = strlen(url);
    if (n < 10 || n >= 240) { return ESP_ERR_INVALID_ARG; }

    if (via_rndis)
    {
        if (gsm_get_network_connect_status_function() == 0 && !ml353_rndis_is_up())
        {
            ESP_LOGW(TAG_UPDATE, "4G URL OTA rejected: 4G not connected");
            return ESP_ERR_INVALID_STATE;
        }
    }
    else if (eth_get_network_cable_status() == 0)
    {
        ESP_LOGW(TAG_UPDATE, "ETH URL OTA rejected: cable disconnected");
        return ESP_ERR_INVALID_STATE;
    }
    return update_start_worker(UPDATE_MODE_URL, url, via_rndis);
}

/* ======================== 兼容原任务控制接口（统一映射到 worker） ======================== */

void update_lwip_task_create(void)
{
    if (sg_updateparam_t.mode == UPDATE_MODE_LWIP && s_worker_task == NULL)
    {
        (void)update_start_server_ota(UPDATE_MODE_LWIP);
    }
}

void update_lwip_delete(void)
{
    /* eth.c 周期调用仅用于回收已退出任务：worker 退出前已自清 s_worker_task 并 vTaskDelete(NULL)，
       此处必须为空操作，严禁取消正在运行的升级任务 */
}

uint8_t update_lwip_is_running(void)
{
    return (s_worker_task != NULL && sg_updateparam_t.mode == UPDATE_MODE_LWIP) ? 1U : 0U;
}

void update_gsm_task_create(void)
{
    if (sg_updateparam_t.mode == UPDATE_MODE_GPRS && s_worker_task == NULL)
    {
        (void)update_start_server_ota(UPDATE_MODE_GPRS);
    }
}

void update_gsm_delete(void)
{
    /* 同 update_lwip_delete：gsm.c 周期调用做回收，网络异常由 HTTP 超时与取消标志处理 */
}

uint8_t update_gsm_is_running(void)
{
    return (s_worker_task != NULL && sg_updateparam_t.mode == UPDATE_MODE_GPRS) ? 1U : 0U;
}

/******************************************  (END OF FILE)  **********************************************/
