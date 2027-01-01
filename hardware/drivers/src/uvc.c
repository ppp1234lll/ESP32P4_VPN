/*
*********************************************************************************************************
*    函 数 名: USB 摄像头驱动模块
*    功能说明: uvc.c
*    形    参: V1.0
*    返 回 值: USB 摄像头（UVC）初始化与测试
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；基于官方 usb_host_uvc 组件，串口打印摄像头参数
*        V1.2    2026-12-28   --       修复 uvc_init 未启动 uvc_stream_task 导致不取流的问题；增加拍照请求标志与 PSRAM JPEG
*                                     缓存，抓帧线程在帧归还前拷贝 SOI~EOI 有效负载并支持写 SD 卡及网页预览
*        V1.1    2026-12-21   --       移入 hardware/drivers，文件名改为 uvc.c；增加 esp_heap_caps.h，补齐 esp_timer 依赖
*                                   （usb_host_uvc 实际版本 2.6.1，接口已核对）
*        V1.3    2026-12-30   --       提取 board_usb_host_init() 共享 USB Host：peripheral_map=BIT0|BIT1 同时开启
*                                      OTG0(UVC 高速口) 与 OTG1(4G RNDIS USB FS，GPIO26/27 内部 FS PHY)；usb_host_install
*                                      与 usb_host_lib_handle_events 任务全局只做一次，避免与 RNDIS CDC 驱动重复安装冲突
*        V1.4    2026-12-30   --       修复 HS 口 UVC 摄像头无法识别与取流：① 配合 sdkconfig 将 CONFIG_USB_HOST_CONTROL_TRANSFER_MAX_SIZE
*                                      由 1025 提至 4096（原值小于摄像头配置描述符 wTotalLength，ENUM 报 "Configuration descriptor
*                                      larger than control transfer max length" 在 CHECK_SHORT_CONFIG_DESC 失败取消）；
*                                      ② 配合 sdkconfig 开启内置 PSRAM（CONFIG_SPIRAM=y, HEX 200MHz），否则 MALLOC_CAP_SPIRAM
*                                      帧缓冲分配报 ESP_ERR_NO_MEM；③ 针对官方 USB Host 库枚举取消后残留 ADDRESS 状态孤儿对象导致
*                                      不再重枚举的问题，加入断电窗口 usb_host_device_free_all() 清理重上电恢复机制（限 5 次）；
*                                      uvc_host_stream_open 失败补充打印错误码。
*        V1.5    2026-12-31   --       新增 uvc_photo_capture_to_file()：抓拍 JPEG 优先按参考工程规范存到
*                                      /sdcard/Snapshot/YYYYMMDD/YYYYMMDDHHMMSS.jpg（自动建目录，失败回退
*                                      /sdcard/photo_YYYYMMDD_HHMMSS.jpg），导出完整路径供平台上传读取。
*********************************************************************************************************
*/
#include "uvc.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "usb/usb_host.h"
#include "usb/uvc_host.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <errno.h>
#include "freertos/semphr.h"
#include "sdcard.h"

static const char *TAG = "uvc";

#define UVC_USB_TASK_PRIORITY   (15)                                    // USB 事件处理任务优先级
#define UVC_USB_TASK_STACK     (4096)                                   // USB 任务栈大小
#define UVC_FRAME_QUEUE_LEN    (3)                                     // 帧队列长度

/* USB 摄像头状态变量 */
static QueueHandle_t s_frame_queue = NULL;
static volatile uint8_t s_dev_connected = 0;
static TaskHandle_t s_stream_task_hdl = NULL;
static usb_host_client_handle_t s_uvc_diag_hdl = NULL;

/*
*********************************************************************************************************
*    函 数 名: uvc_dummy_client_cb
*    功能说明: 诊断辅助 client 的空事件回调（该 client 仅用于只读查询在线设备列表）
*    形    参: e : 事件数据（未使用）
*               a : 用户参数（未使用）
*    返 回 值: 无
*********************************************************************************************************
*/
static void uvc_dummy_client_cb(const usb_host_client_event_msg_t *e, void *a)
{
    (void)e;
    (void)a;
}

/*
*********************************************************************************************************
*    函 数 名: uvc_diag_hdl_pump_task
*    功能说明: 驱动辅助查询 client 的事件队列，避免其客户端消息队列积压
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void uvc_diag_hdl_pump_task(void *arg)
{
    (void)arg;
    while (1)
    {
        if (s_uvc_diag_hdl != NULL)
        {
            usb_host_client_handle_events(s_uvc_diag_hdl, pdMS_TO_TICKS(500));
        }
        else
        {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
}


/* 拍照请求与最近一张 JPEG 缓存（PSRAM） */
static SemaphoreHandle_t s_photo_lock = NULL;
static volatile bool s_photo_req = false;
static volatile bool s_photo_done = false;
static uint8_t *s_photo_jpg = NULL;
static uint32_t s_photo_size = 0;
static char s_photo_state[40] = "NONE";
static char s_photo_path[160] = "";

/*
*********************************************************************************************************
*    函 数 名: uvc_frame_cb
*    功能说明: 收到一帧图像的回调，将帧放入队列等待处理
*    形    参: frame    : 图像帧
*               user_ctx : 用户数据（未使用）
*    返 回 值: true = 帧已处理完；false = 帧被保存，稍后调用 uvc_host_frame_return 归还
*********************************************************************************************************
*/
static bool uvc_frame_cb(const uvc_host_frame_t *frame, void *user_ctx)
{
    (void)user_ctx;

    if (xQueueSendToBack(s_frame_queue, &frame, 0) != pdPASS)
    {
        return true;                   // 队列已满，丢弃该帧并立即归还
    }

    return false;
}

/*
*********************************************************************************************************
*    函 数 名: uvc_event_cb
*    功能说明: USB 摄像头事件回调，打印事件并处理拔出
*    形    参: event    : 事件数据
*               user_ctx : 用户数据（未使用）
*    返 回 值: 无
*********************************************************************************************************
*/
static void uvc_event_cb(const uvc_host_stream_event_data_t *event, void *user_ctx)
{
    (void)user_ctx;

    switch (event->type)
    {
        case UVC_HOST_DEVICE_DISCONNECTED:
            ESP_LOGI(TAG, "UVC: device disconnected");
            s_dev_connected = 0;
            uvc_host_stream_close(event->device_disconnected.stream_hdl);
            break;

        case UVC_HOST_TRANSFER_ERROR:
            ESP_LOGI(TAG, "UVC: transfer error %d", (int)event->transfer_error.error);
            break;

        case UVC_HOST_FRAME_BUFFER_OVERFLOW:
            ESP_LOGI(TAG, "UVC: frame buffer overflow");
            break;

        case UVC_HOST_FRAME_BUFFER_UNDERFLOW:
            ESP_LOGI(TAG, "UVC: frame buffer underflow");
            break;

        default:
            ESP_LOGI(TAG, "UVC: event %d", (int)event->type);
            break;
    }
}

/*
*********************************************************************************************************
*    函 数 名: uvc_usb_lib_task
*    功能说明: USB 主机库事件处理任务
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void uvc_usb_lib_task(void *arg)
{
    uint32_t event_flags;

    (void)arg;
    while (1)
    {
        usb_host_lib_handle_events(portMAX_DELAY, &event_flags);
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS)
        {
            usb_host_device_free_all();
        }
    }
}

static bool s_usb_lib_task_started = false;
static portMUX_TYPE s_usb_host_mux = portMUX_INITIALIZER_UNLOCKED;

/*
*********************************************************************************************************
*    函 数 名: board_usb_host_init
*    功能说明: 板级共享 USB Host 库初始化（幂等，线程安全）。usb_host_install 在 ESP-IDF 中全局单例，
*              本函数统一以 peripheral_map = BIT0 | BIT1 安装：
*                BIT0 = USB-OTG0（高速 DWDC + UTMI PHY）供 UVC 摄像头；
*                BIT1 = USB-OTG1（全速 DWDC + 内部 FS PHY，DM=GPIO26/DP=GPIO27）供 4G RNDIS 网卡。
*              usb_host_lib_handle_events 仅由本函数创建的唯一任务循环调用，供 UVC/RNDIS 共用。
*    形    参: 无
*    返 回 值: ESP_OK 成功；失败返回具体错误码
*********************************************************************************************************
*/
esp_err_t board_usb_host_init(void)
{
    usb_host_lib_info_t info;
    if (usb_host_lib_info(&info) != ESP_OK)
    {
        const usb_host_config_t host_cfg = {
            .skip_phy_setup = false,
            .intr_flags = ESP_INTR_FLAG_LOWMED,
            .peripheral_map = BIT0 | BIT1,
        };
        esp_err_t ret = usb_host_install(&host_cfg);
        if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE)
        {
            ESP_LOGE(TAG, "usb_host_install dual-port failed: %s", esp_err_to_name(ret));
            return ret;
        }
        if (usb_host_lib_info(&info) != ESP_OK)
        {
            ESP_LOGE(TAG, "usb_host_lib_info check failed after install");
            return ESP_ERR_INVALID_STATE;
        }
        ESP_LOGI(TAG, "USB Host library installed (dual port: BIT0 OTG0-UVC + BIT1 OTG1-4G FS)");
    }

    bool need_create = false;
    portENTER_CRITICAL(&s_usb_host_mux);
    if (!s_usb_lib_task_started)
    {
        s_usb_lib_task_started = true;
        need_create = true;
    }
    portEXIT_CRITICAL(&s_usb_host_mux);

    if (need_create)
    {
        if (xTaskCreatePinnedToCore(uvc_usb_lib_task, "usb_lib", UVC_USB_TASK_STACK, NULL,
                                    UVC_USB_TASK_PRIORITY, NULL, tskNO_AFFINITY) != pdPASS)
        {
            portENTER_CRITICAL(&s_usb_host_mux);
            s_usb_lib_task_started = false;
            portEXIT_CRITICAL(&s_usb_host_mux);
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: uvc_print_params
*    功能说明: 打印摄像头当前参数
*    形    参: frame_count : 已接收帧数
*               fps         : 实测帧率
*               last_len    : 最近一帧的数据长度
*    返 回 值: 无
*********************************************************************************************************
*/

static void uvc_print_params(uint32_t frame_count, float fps, uint32_t last_len)
{
    ESP_LOGI(TAG, "UVC: format=%d %dx%d target %dfps | frames=%" PRIu32 " len=%" PRIu32 " real fps=%.1f\r\n",
           (int)UVC_FRAME_FORMAT, UVC_H_RES, UVC_V_RES, UVC_FPS, frame_count, last_len, fps);
}

/*
*********************************************************************************************************
*    函 数 名: uvc_hs_enum_stuck
*    功能说明: 检测 HS 口（OTG0）是否存在“物理有连接(conn=1)，但枚举被取消后残留未配置对象而未进入设备地址列表”的卡死状态
*    形    参: 无
*    返 回 值: true = HS 口有连接但无已完成枚举设备；false = 正常
*********************************************************************************************************
*/
static bool uvc_hs_enum_stuck(void)
{
    uint32_t h0 = *(volatile uint32_t *)0x50000440U;
    if ((h0 & 1U) == 0U)
    {
        return false;   /* HS 口未检测到设备连接，交由正常插拔等待 */
    }
    uint8_t addrs[8] = {0};
    int num = 0;
    if (usb_host_device_addr_list_fill(sizeof(addrs), addrs, &num) != ESP_OK)
    {
        return false;
    }
    for (int i = 0; i < num && i < 8; i++)
    {
        usb_device_handle_t d = NULL;
        if (usb_host_device_open(s_uvc_diag_hdl, addrs[i], &d) == ESP_OK)
        {
            usb_device_info_t di;
            bool is_hs = (usb_host_device_info(d, &di) == ESP_OK && di.parent.port_num == 0U);
            usb_host_device_close(s_uvc_diag_hdl, d);
            if (is_hs) return false;
        }
    }
    return true;
}

/*
*********************************************************************************************************
*    函 数 名: uvc_stream_task
*    功能说明: USB 摄像头取流任务：等待摄像头接入，打印参数并统计帧数、帧长和实测帧率；
*              若 HS 口枚举取消残留孤儿对象导致持续打不开，在断电窗口调用 usb_host_device_free_all()
*              清理残留后重新上电恢复枚举（开机最多自动尝试 5 次，成功取流后不再触发）。
*    形    参: arg : 未使用
*    返 回 值: 无
*********************************************************************************************************
*/
static void uvc_stream_task(void *arg)
{
    const uvc_host_stream_config_t stream_cfg = {
        .event_cb = uvc_event_cb,
        .frame_cb = uvc_frame_cb,
        .user_ctx = NULL,
        .usb = {
            .vid = UVC_HOST_ANY_VID,
            .pid = UVC_HOST_ANY_PID,
            .uvc_stream_index = 0,
        },
        .vs_format = {
            .h_res = UVC_H_RES,
            .v_res = UVC_V_RES,
            .fps = UVC_FPS,
            .format = UVC_FRAME_FORMAT,
        },
        .advanced = {
            .frame_size = 0,
            .number_of_frame_buffers = 3,
            .number_of_urbs = 3,
            .urb_size = 10 * 1024,
            .frame_heap_caps = MALLOC_CAP_SPIRAM,
        },
    };
    uvc_host_stream_hdl_t stream = NULL;

    (void)arg;
    while (1)
    {
        ESP_LOGI(TAG, "UVC: waiting for camera...");
        esp_err_t open_ret = uvc_host_stream_open(&stream_cfg, pdMS_TO_TICKS(UVC_OPEN_TIMEOUT_MS), &stream);
        if (open_ret != ESP_OK)
        {
            static int s_stuck_rounds = 0;
            static int s_recover_total = 0;
            static int64_t s_last_recover_ms = 0;
            ESP_LOGW(TAG, "UVC: stream open failed: %s", esp_err_to_name(open_ret));
            if (uvc_hs_enum_stuck())
            {
                s_stuck_rounds++;
            }
            else
            {
                s_stuck_rounds = 0;
            }
            int64_t now_ms = esp_timer_get_time() / 1000;
            if (s_stuck_rounds >= 3 && s_recover_total < 5 && (now_ms - s_last_recover_ms) > 30000)
            {
                s_stuck_rounds = 0;
                s_last_recover_ms = now_ms;
                s_recover_total++;
                ESP_LOGW(TAG, "UVC: HS device not configured, recovering root ports & freeing stale devs (#%d)", s_recover_total);
                usb_host_lib_set_root_port_power(false);
                vTaskDelay(pdMS_TO_TICKS(500));
                usb_host_device_free_all();
                vTaskDelay(pdMS_TO_TICKS(200));
                usb_host_lib_set_root_port_power(true);
                vTaskDelay(pdMS_TO_TICKS(5000));
                continue;
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        s_dev_connected = 1;
        ESP_LOGI(TAG, "UVC: camera opened, %dx%d@%dfps", UVC_H_RES, UVC_V_RES, UVC_FPS);
        uvc_print_params(0, 0, 0);
        uvc_host_stream_start(stream);

        uint32_t frame_count = 0;
        uint32_t last_len = 0;
        int64_t start_us = esp_timer_get_time();
        while (s_dev_connected)
        {
            uvc_host_frame_t *frame;

            if (xQueueReceive(s_frame_queue, &frame, pdMS_TO_TICKS(UVC_FRAME_TIMEOUT_MS)) != pdPASS)
            {
                ESP_LOGI(TAG, "UVC: frame timeout");
                break;
            }

            frame_count++;
            last_len = frame->data_len;

            /* 网页拍照请求：在本帧归还驱动前拷贝 JPEG 有效负载（去尾部填充字节） */
            if (s_photo_req)
            {
                const uint8_t *p = (const uint8_t *)frame->data;
                uint32_t n = (uint32_t)frame->data_len;
                uint32_t end_pos = n;
                while (end_pos >= 2U && !(p[end_pos - 2U] == 0xFFU && p[end_pos - 1U] == 0xD9U))
                {
                    end_pos--;
                }
                s_photo_req = false;
                if (end_pos < 4U || p[0] != 0xFFU || p[1] != 0xD8U || end_pos > n)
                {
                    if (xSemaphoreTake(s_photo_lock, pdMS_TO_TICKS(100)) == pdPASS)
                    {
                        snprintf(s_photo_state, sizeof(s_photo_state), "非JPEG帧");
                        xSemaphoreGive(s_photo_lock);
                    }
                    s_photo_done = true;
                }
                else
                {
                    uint8_t *nb = (uint8_t *)heap_caps_malloc(end_pos, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    if (nb != NULL)
                    {
                        memcpy(nb, p, end_pos);
                        if (xSemaphoreTake(s_photo_lock, pdMS_TO_TICKS(200)) == pdPASS)
                        {
                            if (s_photo_jpg != NULL) heap_caps_free(s_photo_jpg);
                            s_photo_jpg = nb;
                            s_photo_size = end_pos;
                            snprintf(s_photo_state, sizeof(s_photo_state), "READY");
                            nb = NULL;
                            xSemaphoreGive(s_photo_lock);
                        }
                        if (nb != NULL) heap_caps_free(nb);
                    }
                    s_photo_done = true;
                }
            }

            uvc_host_frame_return(stream, frame);

            if (frame_count % UVC_PRINT_EVERY_N == 0)
            {
                float fps = (float)frame_count * 1000000.0f / (float)(esp_timer_get_time() - start_us);
                uvc_print_params(frame_count, fps, last_len);
            }
        }

        if (s_dev_connected)
        {
            uvc_host_stream_stop(stream);
            uvc_host_stream_close(stream);
            s_dev_connected = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/*
*********************************************************************************************************
*    函 数 名: uvc_init
*    功能说明: 初始化 USB 主机驱动与 UVC 驱动，创建 USB 事件处理任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void uvc_init(void)
{
    const uvc_host_driver_config_t driver_cfg = {
        .driver_task_stack_size = 4 * 1024,
        .driver_task_priority = UVC_USB_TASK_PRIORITY + 1,
        .xCoreID = tskNO_AFFINITY,
        .create_background_task = true,
    };

    s_frame_queue = xQueueCreate(UVC_FRAME_QUEUE_LEN, sizeof(uvc_host_frame_t *));
    ESP_ERROR_CHECK(s_frame_queue == NULL ? ESP_ERR_NO_MEM : ESP_OK);

    /* 共享双端口 USB Host（若已被 4G RNDIS 初始化则复用，不再重复 install） */
    ESP_ERROR_CHECK(board_usb_host_init());
    if (s_uvc_diag_hdl == NULL)
    {
        const usb_host_client_config_t dcfg = {
            .is_synchronous = false,
            .max_num_event_msg = 8,
            .async = { .client_event_callback = uvc_dummy_client_cb, .callback_arg = NULL },
        };
        if (usb_host_client_register(&dcfg, &s_uvc_diag_hdl) == ESP_OK)
        {
            xTaskCreate(uvc_diag_hdl_pump_task, "uvc_diag_p", 3072, NULL, 10, NULL);
        }
    }
    ESP_ERROR_CHECK(uvc_host_install(&driver_cfg));

    if (s_photo_lock == NULL) s_photo_lock = xSemaphoreCreateMutex();
    /* 启动取流任务（此前仅 uvc_test 创建，main.c 只调 uvc_init 时摄像头不会打开取流） */
    if (s_stream_task_hdl == NULL)
    {
        xTaskCreate(uvc_stream_task, "uvc_stream", 6144, NULL, UVC_USB_TASK_PRIORITY - 2, &s_stream_task_hdl);
    }
}

/*
*********************************************************************************************************
*    函 数 名: uvc_test
*    功能说明: 创建 USB 摄像头测试任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void uvc_test(void)
{
    if (s_stream_task_hdl != NULL)
    {
        ESP_LOGI(TAG, "UVC: stream task already running");
        return;
    }
    xTaskCreate(uvc_stream_task, "uvc_test", 6144, NULL, UVC_USB_TASK_PRIORITY - 2, &s_stream_task_hdl);
}

/* 判断 /sdcard 是否确为已挂载文件系统（防止未挂载时写到根目录挂载点目录） */
static bool uvc_sd_ready(void)
{
    sdcard_card_info_t ci;
    return (sdcard_get_card_info(&ci) == ESP_OK);
}

/*
*********************************************************************************************************
*    函 数 名: uvc_photo_mkdir_one
*    功能说明: 创建单级目录，已存在（EEXIST）视为成功
*    形    参: dir : 目录完整路径
*    返 回 值: 0 = 成功或已存在；非 0 = 失败
*********************************************************************************************************
*/
static int uvc_photo_mkdir_one(const char *dir)
{
    if (mkdir(dir, 0775) == 0)
    {
        return 0;
    }
    return (errno == EEXIST) ? 0 : -1;
}

/*
*********************************************************************************************************
*    函 数 名: uvc_photo_capture_to_file
*    功能说明: 从当前取流抓一帧有效 JPEG，写入 SD 卡并导出保存路径；
*              目录规范与参考工程一致：/sdcard/Snapshot/YYYYMMDD/YYYYMMDDHHMMSS.jpg，
*              若子目录创建或打开失败则回退保存到 /sdcard/photo_YYYYMMDD_HHMMSS.jpg。
*    形    参: saved_path : 输出完整保存路径（可为 NULL）
*              path_cap   : saved_path 缓冲容量
*    返 回 值: 0成功 1无摄像头 2抓帧超时 3非JPEG 5SD未挂载 6写文件失败
*********************************************************************************************************
*/
int uvc_photo_capture_to_file(char *saved_path, size_t path_cap)
{
    if (s_stream_task_hdl == NULL || !s_dev_connected)
    {
        snprintf(s_photo_state, sizeof(s_photo_state), "未检测到USB摄像头");
        return 1;
    }
    if (!uvc_sd_ready() && sdcard_init() != ESP_OK)
    {
        snprintf(s_photo_state, sizeof(s_photo_state), "SD卡未挂载");
        return 5;
    }

    s_photo_done = false;
    s_photo_req = true;
    for (int i = 0; i < 150 && !s_photo_done; i++)
    {
        vTaskDelay(pdMS_TO_TICKS(20));   /* 最长等待 3s */
    }
    s_photo_req = false;
    if (!s_photo_done)
    {
        snprintf(s_photo_state, sizeof(s_photo_state), "抓帧超时");
        return 2;
    }
    if (xSemaphoreTake(s_photo_lock, pdMS_TO_TICKS(500)) != pdPASS) return 2;
    if (s_photo_jpg == NULL || s_photo_size == 0)
    {
        xSemaphoreGive(s_photo_lock);
        return 3;
    }

    /* 按参考工程命名规范生成 /sdcard/Snapshot/YYYYMMDD/YYYYMMDDHHMMSS.jpg */
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char dir_root[48];
    char dir_date[96];
    char name[160];

    snprintf(dir_root, sizeof(dir_root), SDCARD_MOUNT_POINT "/Snapshot");
    snprintf(dir_date, sizeof(dir_date), "%.24s/%04d%02d%02d",
             dir_root, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday);
    snprintf(name, sizeof(name), "%.63s/%04d%02d%02d%02d%02d%02d.jpg",
             dir_date, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec);

    FILE *fp = NULL;
    if (uvc_photo_mkdir_one(dir_root) == 0 && uvc_photo_mkdir_one(dir_date) == 0)
    {
        fp = fopen(name, "wb");
    }
    if (fp == NULL)
    {
        /* 回退根目录，避免日期子目录异常导致照片丢失 */
        snprintf(name, sizeof(name), SDCARD_MOUNT_POINT "/photo_%04d%02d%02d_%02d%02d%02d.jpg",
                 tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
        fp = fopen(name, "wb");
    }
    if (fp == NULL)
    {
        snprintf(s_photo_state, sizeof(s_photo_state), "SD写文件失败");
        xSemaphoreGive(s_photo_lock);
        return 6;
    }
    size_t wr = fwrite(s_photo_jpg, 1, s_photo_size, fp);
    fclose(fp);
    if (wr != (size_t)s_photo_size)
    {
        snprintf(s_photo_state, sizeof(s_photo_state), "SD写入不完整");
        xSemaphoreGive(s_photo_lock);
        return 6;
    }
    snprintf(s_photo_path, sizeof(s_photo_path), "%.159s", name);
    snprintf(s_photo_state, sizeof(s_photo_state), "READY");
    if (saved_path != NULL && path_cap > 0)
    {
        snprintf(saved_path, path_cap, "%s", name);
    }
    xSemaphoreGive(s_photo_lock);
    ESP_LOGI(TAG, "UVC: photo saved %s (%u bytes)", name, (unsigned)s_photo_size);
    return 0;
}

uint8_t    uvc_photo_is_camera_ready(void) { return s_dev_connected ? 1U : 0U; }
const char *uvc_photo_get_state(void)  { return s_photo_state; }
uint32_t   uvc_photo_get_size(void)    { return s_photo_size; }
const char *uvc_photo_get_path(void)   { return s_photo_path; }



uint32_t uvc_photo_copy_jpeg(uint8_t *dst, uint32_t dst_cap)
{
    uint32_t ret = 0;
    if (dst == NULL || s_photo_lock == NULL) return 0;
    if (xSemaphoreTake(s_photo_lock, pdMS_TO_TICKS(500)) == pdPASS)
    {
        if (s_photo_jpg != NULL && s_photo_size > 0 && s_photo_size <= dst_cap)
        {
            memcpy(dst, s_photo_jpg, s_photo_size);
            ret = s_photo_size;
        }
        xSemaphoreGive(s_photo_lock);
    }
    return ret;
}
/******************************************  (END OF FILE) **********************************************/
