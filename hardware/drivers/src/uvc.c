/*
*********************************************************************************************************
*    函 数 名: USB 摄像头驱动模块
*    功能说明: uvc.c
*    形    参: V1.0
*    返 回 值: USB 摄像头（UVC）初始化与测试
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；基于官方 usb_host_uvc 组件，串口打印摄像头参数
*        V1.1    2026-12-21   --       移入 hardware/drivers，文件名改为 uvc.c；增加 esp_heap_caps.h，补齐 esp_timer 依赖
*                                   （usb_host_uvc 实际版本 2.6.1，接口已核对）
*********************************************************************************************************
*/
#include "uvc.h"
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

#define UVC_USB_TASK_PRIORITY   (15)                                    // USB 事件处理任务优先级
#define UVC_USB_TASK_STACK     (4096)                                   // USB 任务栈大小
#define UVC_FRAME_QUEUE_LEN    (3)                                     // 帧队列长度

/* USB 摄像头状态变量 */
static QueueHandle_t s_frame_queue = NULL;
static volatile uint8_t s_dev_connected = 0;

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
            printf("UVC: device disconnected\r\n");
            s_dev_connected = 0;
            uvc_host_stream_close(event->device_disconnected.stream_hdl);
            break;

        case UVC_HOST_TRANSFER_ERROR:
            printf("UVC: transfer error %d\r\n", (int)event->transfer_error.error);
            break;

        case UVC_HOST_FRAME_BUFFER_OVERFLOW:
            printf("UVC: frame buffer overflow\r\n");
            break;

        case UVC_HOST_FRAME_BUFFER_UNDERFLOW:
            printf("UVC: frame buffer underflow\r\n");
            break;

        default:
            printf("UVC: event %d\r\n", (int)event->type);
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
    printf("UVC: format=%d %dx%d target %dfps | frames=%" PRIu32 " len=%" PRIu32 " real fps=%.1f\r\n",
           (int)UVC_FRAME_FORMAT, UVC_H_RES, UVC_V_RES, UVC_FPS, frame_count, last_len, fps);
}

/*
*********************************************************************************************************
*    函 数 名: uvc_stream_task
*    功能说明: USB 摄像头测试任务：等待摄像头接入，打印参数，统计帧数、帧长和实测帧率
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
        printf("UVC: waiting for camera...\r\n");
        if (uvc_host_stream_open(&stream_cfg, pdMS_TO_TICKS(UVC_OPEN_TIMEOUT_MS), &stream) != ESP_OK)
        {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        s_dev_connected = 1;
        printf("UVC: camera opened, %dx%d@%dfps\r\n", UVC_H_RES, UVC_V_RES, UVC_FPS);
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
                printf("UVC: frame timeout\r\n");
                break;
            }

            frame_count++;
            last_len = frame->data_len;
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
    const usb_host_config_t host_cfg = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LOWMED,
    };
    const uvc_host_driver_config_t driver_cfg = {
        .driver_task_stack_size = 4 * 1024,
        .driver_task_priority = UVC_USB_TASK_PRIORITY + 1,
        .xCoreID = tskNO_AFFINITY,
        .create_background_task = true,
    };

    s_frame_queue = xQueueCreate(UVC_FRAME_QUEUE_LEN, sizeof(uvc_host_frame_t *));
    ESP_ERROR_CHECK(s_frame_queue == NULL ? ESP_ERR_NO_MEM : ESP_OK);

    ESP_ERROR_CHECK(usb_host_install(&host_cfg));
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(uvc_usb_lib_task, "uvc_usb_lib", UVC_USB_TASK_STACK, NULL,
                                           UVC_USB_TASK_PRIORITY, NULL, tskNO_AFFINITY) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(uvc_host_install(&driver_cfg));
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
    xTaskCreate(uvc_stream_task, "uvc_test", 4096, NULL, UVC_USB_TASK_PRIORITY - 2, NULL);
}
/******************************************  (END OF FILE) **********************************************/
