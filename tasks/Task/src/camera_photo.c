/*
*********************************************************************************************************
*    函 数 名: USB 摄像头抓拍与平台上传模块
*    功能说明: camera_photo.c（参考工程 door_photo.c 的 ESP32-P4 UVC 适配版）
*              触发抓拍后：① JPEG 保存到 SD 卡 /sdcard/Snapshot/YYYYMMDD/YYYYMMDDHHMMSS.jpg；
*              ② 按 configUSE_PHOTO_UPLOAD 开关，经日志相同的 HTTP 三步分片通道
*              （/fnwlw/oss/log/upload/start|chunk|finish，logType=PHOTO）上传到平台；
*              上传数据源读取刚落盘的 SD 文件，保证平台收到的图片与 SD 存证完全一致。
*    形    参: V1.0
*    返 回 值: 抓拍、SD 存证与平台上传业务逻辑实现
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-31   --       建立文件：UVC 抓拍存 SD + 平台 HTTP 分片上传（logType=PHOTO），支持
*                                     Web/平台指令/Shell/箱门开沿四种触发方式与链路自动选择（有线/4G RNDIS）
*        V1.1    2026-12-31   --       configUSE_PHOTO_UPLOAD 默认改为 0（关闭图片上传）；上传专用的数据源
*                                     回调、上下文变量与局部变量全部纳入宏条件编译，关闭时只编译存 SD 流程
*        V1.2    2026-12-31   --       箱门开沿判据对齐控制板协议（DS: 1=关 / 2=开）
*        V1.3    2026-12-31   --       箱门抓拍直接读 ctrl_board 镜像 DS（不再经 det_get_cabinet_door_status）
*        V1.4    2026-12-31   --       移除本机门磁 #else 分支（det_get_cabinet_door_status 已删除）
*        V1.5    2026-12-31   --       纠正箱门开沿判据：按采集板源码实证 DS 1=开 / 2=关，开沿改为 door==1、
*                                     默认/未取到有效值按关(2)处理（原 door==2 反了，会在关门时误抓拍）
*        V1.6    2026-12-31   --       开门触发改为事件驱动：新增 camera_photo_door_open_event() 接口与待抓拍
*                                     合并队列（10s 冷却去重、忙时保留重试、30s 过期丢弃、上电不误拍），
*                                     触发后统一走 camera_photo_trigger 与既有 camera_photo_exec_once，
*                                     SD 存储与平台上传逻辑完全不变
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"
#include "camera_photo.h"
#include "ml353_rndis.h"
#include "esp_log.h"
#include <sys/stat.h>
#include <stdarg.h>

static const char *TAG = "cam_photo";

/* ---------------- 参数宏定义 ---------------- */
#define CAMERA_PHOTO_POLL_MS            200U        /* 后台任务节拍（兼作门开待抓拍请求检查周期） */
#define CAMERA_PHOTO_COOLDOWN_MS        10000U      /* 相邻两次抓拍最小间隔（毫秒） */
#define CAMERA_PHOTO_DOOR_WAIT_MAX_MS   30000U      /* 门开待抓拍最长等待（忙/摄像头未就绪时保留，超时丢弃） */
#define CAMERA_PHOTO_TASK_STK           12288U      /* 任务栈大小（字节），满足 esp_http_client + cJSON 调用深度 */
#define CAMERA_PHOTO_TASK_PRIO          4U          /* 任务优先级：低于采集与通信主任务 */
#define CAMERA_PHOTO_STATE_MAX          96U         /* 状态描述字符串缓冲长度 */
#if (configUSE_PHOTO_UPLOAD == 1)
#define CAMERA_PHOTO_UPLOAD_TYPE        "PHOTO"     /* 平台上传文件类型（与参考工程 door_photo 一致） */
#endif

/* ---------------- 静态变量 ---------------- */
static SemaphoreHandle_t s_snap_sem = NULL;         /* 抓拍请求信号量（二值） */
static SemaphoreHandle_t s_state_lock = NULL;       /* 状态字符串互斥锁 */
static TaskHandle_t s_task_hdl = NULL;              /* 后台任务句柄 */
static volatile uint8_t s_busy = 0U;                /* 1 = 正在抓拍/上传（含已排队请求） */
static volatile uint8_t s_req_src = 0U;             /* 当前排队请求的触发来源 camera_photo_src_t */
static volatile int s_last_ret = 0;                 /* 最近一次执行结果码 */
static char s_upload_state[CAMERA_PHOTO_STATE_MAX] = "尚未抓拍";
static int64_t s_last_snap_ms = 0;                  /* 上一次执行抓拍的时刻（ms），仅抓拍任务内读写 */
static volatile uint8_t s_door_pending = 0U;        /* 1=有门开事件等待抓拍（多源重复事件合并为一次） */
static volatile uint32_t s_door_first_ms = 0U;      /* 本次待抓拍首次收到门开事件的时刻（ms） */
static volatile uint32_t s_last_door_snap_ms = 0U;  /* 上一次受理门开抓拍的时刻（ms），0 表示尚未因门开拍过 */

#if (configUSE_PHOTO_UPLOAD == 1)
/* 当前上传文件数据源上下文（仅由后台抓拍任务单线程访问，仅图片上传开启时编译） */
static char s_up_file_path[160] = {0};              /* SD 卡完整文件路径 */
static uint32_t s_up_file_size = 0U;                /* SD 文件字节数 */
static FILE *s_up_fp = NULL;                        /* 上传读取文件句柄 */
#endif

/*
*********************************************************************************************************
*    函 数 名: camera_photo_set_state
*    功能说明: 线程安全更新上传状态描述字符串
*    形    参: fmt : 格式化字符串
*              ... : 可变参数
*    返 回 值: 无
*********************************************************************************************************
*/
static void camera_photo_set_state(const char *fmt, ...)
{
    va_list ap;

    if (s_state_lock != NULL && xSemaphoreTake(s_state_lock, pdMS_TO_TICKS(200)) != pdPASS)
    {
        return;
    }
    va_start(ap, fmt);
    (void)vsnprintf(s_upload_state, sizeof(s_upload_state), fmt, ap);
    va_end(ap);
    if (s_state_lock != NULL)
    {
        (void)xSemaphoreGive(s_state_lock);
    }
}

#if (configUSE_PHOTO_UPLOAD == 1)
/*
*********************************************************************************************************
*    函 数 名: camera_photo_src_open
*    功能说明: 上传数据源回调——打开刚保存到 SD 卡的照片文件
*    形    参: 无
*    返 回 值: 0 成功；-1 失败
*********************************************************************************************************
*/
static int8_t camera_photo_src_open(void)
{
    if (s_up_file_path[0] == '\0')
    {
        return -1;
    }
    s_up_fp = fopen(s_up_file_path, "rb");
    if (s_up_fp == NULL)
    {
        ESP_LOGW(TAG, "upload open SD file failed: %s", s_up_file_path);
        return -1;
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: camera_photo_src_read
*    功能说明: 上传数据源回调——从 SD 卡照片文件顺序读取分片数据
*    形    参: buf : 读取缓冲；size : 期望读取字节数；read_len : 输出实际读取字节数
*    返 回 值: 0 成功；-1 失败
*********************************************************************************************************
*/
static int8_t camera_photo_src_read(uint8_t *buf, uint32_t size, int *read_len)
{
    size_t n;

    if (s_up_fp == NULL || buf == NULL || read_len == NULL)
    {
        return -1;
    }
    n = fread(buf, 1U, (size_t)size, s_up_fp);
    if (n == 0U && ferror(s_up_fp) != 0)
    {
        ESP_LOGW(TAG, "upload read SD file error");
        return -1;
    }
    *read_len = (int)n;
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: camera_photo_src_close
*    功能说明: 上传数据源回调——关闭 SD 卡照片文件句柄
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static void camera_photo_src_close(void)
{
    if (s_up_fp != NULL)
    {
        (void)fclose(s_up_fp);
        s_up_fp = NULL;
    }
}

/*
*********************************************************************************************************
*    函 数 名: camera_photo_src_size
*    功能说明: 上传数据源回调——返回本次上传照片的文件字节数
*    形    参: 无
*    返 回 值: 文件字节数
*********************************************************************************************************
*/
static uint32_t camera_photo_src_size(void)
{
    return s_up_file_size;
}

static const upload_http_source_t s_photo_source =
{
    camera_photo_src_open,
    camera_photo_src_read,
    camera_photo_src_close,
    camera_photo_src_size,
};
#endif /* configUSE_PHOTO_UPLOAD */

/*
*********************************************************************************************************
*    函 数 名: camera_photo_exec_once
*    功能说明: 执行一次完整的“抓拍 -> 存 SD 卡 -> 上传平台”流程（在后台抓拍任务上下文调用）
*    形    参: src : 触发来源 camera_photo_src_t
*    返 回 值: 无
*********************************************************************************************************
*/
static void camera_photo_exec_once(uint8_t src)
{
    char path[160] = {0};
    int rc;
#if (configUSE_PHOTO_UPLOAD == 1)
    char fname[40] = {0};
    struct stat st;
    bool cand[2];
    int cand_num = 0;
    int ci;
#endif

    s_last_snap_ms = esp_timer_get_time() / 1000LL;
    camera_photo_set_state("抓拍中...");
    rc = uvc_photo_capture_to_file(path, sizeof(path));
    if (rc != 0)
    {
        s_last_ret = rc;
        camera_photo_set_state("抓拍/存SD失败 rc=%d", rc);
        ESP_LOGW(TAG, "capture failed, src=%u rc=%d", (unsigned)src, rc);
        return;
    }

    ESP_LOGI(TAG, "snapshot saved to SD: %s (src=%u)", path, (unsigned)src);
#if (configUSE_PHOTO_UPLOAD == 1)
    if (stat(path, &st) != 0 || st.st_size <= 0)
    {
        s_last_ret = (int)UPLOAD_HTTP_ERR_FILE;
        camera_photo_set_state("已存SD，读取文件失败");
        ESP_LOGW(TAG, "stat photo failed: %s", path);
        return;
    }

    /* 按传输模式排出候选链路优先级，首选上传失败时自动切换另一条可用链路重试 */
    {
        bool eth_ok = (app_get_network_mode() != SERVER_MODE_GPRS &&
                       eth_get_network_cable_status() != 0U);
        bool gprs_ok = ml353_rndis_is_up();
        if (app_get_network_mode() == SERVER_MODE_GPRS)
        {
            if (gprs_ok) cand[cand_num++] = true;
            if (eth_ok)  cand[cand_num++] = false;
        }
        else
        {
            if (eth_ok)  cand[cand_num++] = false;
            if (gprs_ok) cand[cand_num++] = true;
        }
    }

    if (cand_num == 0)
    {
        s_last_ret = (int)UPLOAD_HTTP_ERR_NET;
        camera_photo_set_state("已存SD，上传失败：无可用网络");
        ESP_LOGW(TAG, "no network link for upload, photo kept on SD: %s", path);
        return;
    }

    /* 上传文件名取 SD 路径最后一段（YYYYMMDDHHMMSS.jpg），循环尝试候选链路 */
    {
        const char *base = strrchr(path, '/');
        base = (base != NULL) ? (base + 1) : path;
        snprintf(fname, sizeof(fname), "%.39s", base);
        snprintf(s_up_file_path, sizeof(s_up_file_path), "%.159s", path);
        s_up_file_size = (uint32_t)st.st_size;

        for (ci = 0; ci < cand_num; ci++)
        {
            bool via_rndis = cand[ci];
            int http_status = 0;
            int8_t up_ret;
            upload_http_request_t req = {0};
            req.upload_file_name = fname;
            req.log_type = CAMERA_PHOTO_UPLOAD_TYPE;
            req.finish_md5_enable = UPLOAD_HTTP_FINISH_MD5_DISABLE;
            req.via_rndis = via_rndis;

            camera_photo_set_state("已存SD，上传平台中（%s）...", via_rndis ? "4G" : "有线");
            ESP_LOGI(TAG, "uploading %s (%lu bytes) via %s, logType=%s",
                     fname, (unsigned long)s_up_file_size,
                     via_rndis ? "4G_RNDIS" : "ETH", CAMERA_PHOTO_UPLOAD_TYPE);

            up_ret = upload_http_file_function_ex(&req, &s_photo_source, &http_status);
            if (up_ret == UPLOAD_HTTP_OK)
            {
                s_last_ret = 0;
                camera_photo_set_state("已存SD并上传成功（%s）", via_rndis ? "4G" : "有线");
                ESP_LOGI(TAG, "photo upload OK: %s via %s", fname, via_rndis ? "4G_RNDIS" : "ETH");
                break;
            }
            s_last_ret = (int)up_ret;
            ESP_LOGW(TAG, "photo upload via %s FAILED ret=%d http_status=%d",
                     via_rndis ? "4G_RNDIS" : "ETH", (int)up_ret, http_status);
        }

        s_up_file_path[0] = '\0';
        s_up_file_size = 0U;
        if (s_last_ret != 0)
        {
            camera_photo_set_state("已存SD，上传失败 ret=%d", s_last_ret);
        }
    }
#else
    s_last_ret = 0;
    camera_photo_set_state("已存SD（上传功能关闭）");
#endif
}

/*
*********************************************************************************************************
*    函 数 名: camera_photo_task
*    功能说明: 抓拍上传后台任务主循环：处理外部信号量抓拍请求与门开事件待抓拍请求（统一走现有存传流程）
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void camera_photo_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "camera photo task started (upload=%d, door trigger=event)", configUSE_PHOTO_UPLOAD);

    while (1)
    {
        BaseType_t got = xSemaphoreTake(s_snap_sem, pdMS_TO_TICKS(CAMERA_PHOTO_POLL_MS));

        if (got == pdPASS)
        {
            uint8_t src = s_req_src;

            camera_photo_exec_once(src);
            s_busy = 0U;
        }

        /* 门开待抓拍处理：复用 camera_photo_trigger 投递到同一抓拍/存储/上传流程，不在此处重写存传逻辑 */
        if (s_door_pending)
        {
            uint32_t now = (uint32_t)(esp_timer_get_time() / 1000LL);

            if ((uint32_t)(now - s_door_first_ms) > CAMERA_PHOTO_DOOR_WAIT_MAX_MS)
            {
                s_door_pending = 0U;
                ESP_LOGW(TAG, "door-open capture dropped: busy/cooldown or camera not ready over %ums",
                         (unsigned)CAMERA_PHOTO_DOOR_WAIT_MAX_MS);
            }
            else if (s_busy == 0U &&
                     (s_last_snap_ms == 0LL ||
                      (now - (uint32_t)s_last_snap_ms) >= CAMERA_PHOTO_COOLDOWN_MS))
            {
                int rc = camera_photo_trigger(CAMERA_PHOTO_SRC_DOOR);

                if (rc == 0)
                {
                    s_last_door_snap_ms = now;
                    s_door_pending = 0U;
                    ESP_LOGI(TAG, "door open capture triggered (CAMERA_PHOTO_SRC_DOOR)");
                }
                /* rc=-1 忙 / rc=1 摄像头未就绪：保留待抓拍标志，下个 200ms 节拍自动重试 */
            }
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: camera_photo_task_create
*    功能说明: 创建抓拍上传后台任务与同步信号量（幂等，可重复调用）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void camera_photo_task_create(void)
{
    if (s_snap_sem == NULL)
    {
        s_snap_sem = xSemaphoreCreateBinary();
    }
    if (s_state_lock == NULL)
    {
        s_state_lock = xSemaphoreCreateMutex();
    }
    if (s_snap_sem == NULL || s_state_lock == NULL)
    {
        ESP_LOGE(TAG, "create semaphores failed");
        return;
    }
    if (s_task_hdl == NULL)
    {
        if (xTaskCreate(camera_photo_task, "camera_photo", CAMERA_PHOTO_TASK_STK, NULL,
                        CAMERA_PHOTO_TASK_PRIO, &s_task_hdl) != pdPASS)
        {
            s_task_hdl = NULL;
            ESP_LOGE(TAG, "create camera_photo task failed");
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: camera_photo_trigger
*    功能说明: 异步触发一次“抓拍 -> 存 SD 卡 -> 上传平台”（立即返回，不阻塞调用方任务）
*    形    参: src : 触发来源 camera_photo_src_t
*    返 回 值: 0 已受理；1 任务未启动或摄像头未连接；-1 正在抓拍/上传中（忙）
*********************************************************************************************************
*/
int camera_photo_trigger(uint8_t src)
{
    static portMUX_TYPE s_trig_mux = portMUX_INITIALIZER_UNLOCKED;

    portENTER_CRITICAL(&s_trig_mux);
    if (s_task_hdl == NULL || s_snap_sem == NULL)
    {
        portEXIT_CRITICAL(&s_trig_mux);
        return 1;
    }
    if (s_busy != 0U)
    {
        portEXIT_CRITICAL(&s_trig_mux);
        return -1;
    }
    if (!uvc_photo_is_camera_ready())
    {
        portEXIT_CRITICAL(&s_trig_mux);
        return 1;
    }
    s_busy = 1U;
    s_req_src = src;
    portEXIT_CRITICAL(&s_trig_mux);

    if (xSemaphoreGive(s_snap_sem) != pdPASS)
    {
        s_busy = 0U;
        return -1;
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: camera_photo_door_open_event
*    功能说明: 箱门开启事件入口（由控制板模块在检测到开门时调用）：
*              一次开门常连发 0xC1、0xC2(DS=1) 并被随后的 0xE1 刷新印证，本函数把重复通知合并成一个
*              待抓拍请求；冷却期内的重复通知忽略。仅置标志位立即返回，不阻塞控制板串口任务。
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void camera_photo_door_open_event(void)
{
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000LL);

    if (s_task_hdl == NULL || s_snap_sem == NULL)
    {
        return;     /* 抓拍任务未创建（如 configUSE_UVC=0）时不做处理 */
    }
    if (s_last_door_snap_ms != 0U &&
        (uint32_t)(now - s_last_door_snap_ms) < CAMERA_PHOTO_COOLDOWN_MS)
    {
        return;     /* 距上次门开抓拍不足 10s：视为同一次开门连发帧或抖动，去重忽略 */
    }
    if (!s_door_pending)
    {
        s_door_first_ms = now;
        s_door_pending = 1U;
        ESP_LOGI(TAG, "door open event received, capture queued");
    }
}

/*
*********************************************************************************************************
*    函 数 名: camera_photo_is_busy
*    功能说明: 查询当前是否正在抓拍或上传（含已排队未执行的请求）
*    形    参: 无
*    返 回 值: 1 忙；0 空闲
*********************************************************************************************************
*/
uint8_t camera_photo_is_busy(void)
{
    return s_busy;
}

/*
*********************************************************************************************************
*    函 数 名: camera_photo_get_last_ret
*    功能说明: 获取最近一次抓拍上传结果码
*    形    参: 无
*    返 回 值: 0 成功；>0 抓拍/SD 错误码（1/2/3/5/6）；<0 上传 HTTP 错误码（UPLOAD_HTTP_ERR_*）
*********************************************************************************************************
*/
int camera_photo_get_last_ret(void)
{
    return s_last_ret;
}

/*
*********************************************************************************************************
*    函 数 名: camera_photo_get_upload_state
*    功能说明: 获取当前/最近一次抓拍上传状态描述字符串（静态缓冲，供 Web JSON 输出）
*    形    参: 无
*    返 回 值: 状态字符串指针（永不为 NULL）
*********************************************************************************************************
*/
const char *camera_photo_get_upload_state(void)
{
    return s_upload_state;
}
/******************************************  (END OF FILE) **********************************************/
