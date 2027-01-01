/*
*********************************************************************************************************
*    函 数 名: 业务系统启动初始化与任务创建
*    功能说明: start.c（参考工程 start.c 的 ESP32-P4 移植版）
*    形    参: V1.2
*    返 回 值: 芯片 ID 读取、NVS/FATFS 存储挂载、参数与日志初始化、各 FreeRTOS 业务任务创建
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh    参考工程初始版本
*        V1.2    2026-12-26   --       移植 ESP32-P4：不再调用 vTaskStartScheduler（调度器已由 ESP-IDF 启动），
*                                      任务栈单位改为字节，去掉 taskENTER_CRITICAL 内建任务；存储改用
*                                      NVS(save.c)；/logs FATFS 由 log_init_function 内部挂载
*        V1.3   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*        V1.4    2026-12-28   --       参数加载完成后立即下发固定 IP/MAC（禁用 DHCP），保证本地 Web 启动时静态地址已生效
*        V1.5    2026-12-31   --       在 configUSE_UVC=1 时创建 camera_photo 抓拍上传后台任务
*        V1.6    2026-12-31   --       在 configUSE_CTRL_BOARD=1 时创建控制板串口通信任务
*        V1.7    2026-12-31   --       删除 STM32 遗留空函数 PVD_Init（P4 掉电检测已由 bsp_key PWR GPIO23 负责）
*        V1.8    2026-12-31   --       隧道任务创建条件由 configUSE_ECM_COMM 改为 configUSE_CAM_TUNNEL（默认 1，4G RNDIS raw 隧道）
*        V1.9    2027-01-01   --       在 local_web_start() 前调用 update_init()，提前初始化 OTA 会话锁、进度快照与回滚标记确认
*********************************************************************************************************
*/
#include "main.h"
#include "esp_log.h"
#include "start.h"

static const char *TAG = "start";

ChipID_t g_chipid_t = {0};
TaskHandle_t StartTask_Handler = NULL;

static bool s_bsp_started = false;/*
*********************************************************************************************************
*    函 数 名: start_bsp_init
*    功能说明: 业务层基础初始化（各驱动在 app_main 中已初始化，本函数仅做幂等补充与默认 NVS 初始化）
*********************************************************************************************************
*/
void start_bsp_init(void)
{
    if (s_bsp_started) return;
    start_get_device_id();
    bsp_InitRtc();
    (void)ethernet_init();
    (void)ml353_init();
    s_bsp_started = true;
}

/*
*********************************************************************************************************
*    函 数 名: start_get_device_id
*    功能说明: 从 eFuse MAC 生成 3 个 16 位字作为本机唯一 ID
*********************************************************************************************************
*/
void start_get_device_id(void)
{
    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    g_chipid_t.id[0] = ((uint32_t)mac[0] << 8) | mac[1];
    g_chipid_t.id[1] = ((uint32_t)mac[2] << 8) | mac[3];
    g_chipid_t.id[2] = ((uint32_t)mac[4] << 8) | mac[5];
}

/*******************************************************************************************************
*    函 数 名: start_get_device_id_hex
*    功能说明: start_get_device_id_hex（业务接口实现）
*    形    参: id
*    返 回 值: void
*******************************************************************************************************/
void start_get_device_id_hex(uint32_t *id)
{
    if (id == NULL) return;
    id[0] = g_chipid_t.id[0];
    id[1] = g_chipid_t.id[1];
    id[2] = g_chipid_t.id[2];
}

/*******************************************************************************************************
*    函 数 名: start_get_device_id_str
*    功能说明: start_get_device_id_str（业务接口实现）
*    形    参: str
*    返 回 值: void
*******************************************************************************************************/
void start_get_device_id_str(uint8_t *str)
{
    if (str == NULL) return;
    sprintf((char *)str, "%04lX%04lX%04lX",
            (unsigned long)(g_chipid_t.id[0] & 0xFFFFU),
            (unsigned long)(g_chipid_t.id[1] & 0xFFFFU),
            (unsigned long)(g_chipid_t.id[2] & 0xFFFFU));
}

/* ======================== FreeRTOS 任务包装（ESP-IDF 栈深度单位为字节） ======================== */

#define START_TASK_PRIO         (5U)
#define START_STK_SIZE          (8192U)

/*******************************************************************************************************
*    函 数 名: alarm_task_entry
*    功能说明: alarm_task_entry（业务接口实现）
*    形    参: pv
*    返 回 值: static void
*******************************************************************************************************/
static void alarm_task_entry(void *pv)
{
    (void)pv;
    alarm_task_function();
    vTaskDelete(NULL);
}

/*******************************************************************************************************
*    函 数 名: app_task_entry
*    功能说明: app_task_entry（业务接口实现）
*    形    参: pv
*    返 回 值: static void
*******************************************************************************************************/
static void app_task_entry(void *pv)
{
    (void)pv;
    app_task_function();
    vTaskDelete(NULL);
}

/*******************************************************************************************************
*    函 数 名: eth_task_entry
*    功能说明: eth_task_entry（业务接口实现）
*    形    参: pv
*    返 回 值: static void
*******************************************************************************************************/
static void eth_task_entry(void *pv)
{
    (void)pv;
    eth_task_function();
    vTaskDelete(NULL);
}

/*******************************************************************************************************
*    函 数 名: det_task_entry
*    功能说明: det_task_entry（业务接口实现）
*    形    参: pv
*    返 回 值: static void
*******************************************************************************************************/
static void det_task_entry(void *pv)
{
    (void)pv;
    det_task_function();
    vTaskDelete(NULL);
}

/*******************************************************************************************************
*    函 数 名: gsm_task_entry
*    功能说明: gsm_task_entry（业务接口实现）
*    形    参: pv
*    返 回 值: static void
*******************************************************************************************************/
static void gsm_task_entry(void *pv)
{
    (void)pv;
    gsm_task_function();
    vTaskDelete(NULL);
}

/*******************************************************************************************************
*    函 数 名: dtu_task_entry
*    功能说明: dtu_task_entry（业务接口实现）
*    形    参: pv
*    返 回 值: static void
*******************************************************************************************************/
static void dtu_task_entry(void *pv)
{
    (void)pv;
    dtu_task_function();
    vTaskDelete(NULL);
}

/*******************************************************************************************************
*    函 数 名: start_task_main
*    功能说明: start_task_main（业务接口实现）
*    形    参: pv
*    返 回 值: static void
*******************************************************************************************************/
static void start_task_main(void *pv)
{
    (void)pv;

    ESP_LOGI(TAG, "[start] %lu ms: bsp/nvs begin", (unsigned long)(uint32_t)(esp_timer_get_time() / 1000));
    start_bsp_init();
    esp_err_t nvs_ret = nvs_flash_init();
    if (nvs_ret == ESP_ERR_NVS_NO_FREE_PAGES || nvs_ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        (void)nvs_flash_erase();
        (void)nvs_flash_init();
    }
    wdt_feed();

    dtu_init_function();                /* 先建 RS485 队列，供 app/dtu 任务使用 */
    save_init_function();               /* NVS 参数区 nvs_cfg 初始化 */
    com_recevie_function_init();        /* 协议组帧队列 */
    app_get_storage_param_function();   /* 读取全部持久化参数 */
    my_app_run_param_init();            /* 运行时参数派生初始化 */
    eth_apply_static_ip_function();     /* 固定 IP 模式：下发本机 IP/掩码/网关/DNS/MAC（先于本地 Web 启动） */
    wdt_feed();

    ESP_LOGI(TAG, "[start] %lu ms: log_init begin", (unsigned long)(uint32_t)(esp_timer_get_time() / 1000));
    log_init_function();                /* 日志批次初始化/一致性修复 */
    wdt_feed();

    send_task_init();                   /* 内部创建消息池、队列和 send_task */

    update_init();                      /* 初始化 OTA 会话锁/进度快照（含可选回滚自检标记确认） */
    if (local_web_start() == ESP_OK) {
        ESP_LOGI(TAG, "[start] local web started on :80");
    }

    xTaskCreate(alarm_task_entry, "alarm_task", 4096, NULL, 11, NULL);
    xTaskCreate(det_task_entry, "det_task", 4096, NULL, 12, NULL);
    xTaskCreate(app_task_entry, "app_task", 8192, NULL, 16, NULL);
    xTaskCreate(eth_task_entry, "eth_task", 8192, NULL, 13, NULL);
    xTaskCreate(gsm_task_entry, "gsm_task", 8192, NULL, 14, NULL);
    xTaskCreate(dtu_task_entry, "dtu_task", 4096, NULL, 7, NULL);
#if (configUSE_CAM_TUNNEL == 1)
    xTaskCreate(cam_tunnel_task, "cam_tunnel_task", 8192, NULL, 4, NULL);
#endif
#if (configUSE_UVC == 1)
    camera_photo_task_create();     /* USB 摄像头抓拍存 SD 并上传平台任务（含箱门开沿监测） */
#endif
#if (configUSE_CTRL_BOARD == 1)
    ctrl_board_task_create();       /* 控制板串口通信：0xE1 轮询参数、事件接收并触发上报 */
#endif

    wdt_feed();
    ESP_LOGI(TAG, "[start] tasks created, free heap: %lu bytes", (unsigned long)esp_get_free_heap_size());
    vTaskDelete(NULL); /* 删除启动任务自身，ESP-IDF 空闲任务会自动回收 TCB */
}

/*
*********************************************************************************************************
*    函 数 名: start_task_create
*    功能说明: 创建启动任务（ESP-IDF 调度器已在运行，严禁重复调用 vTaskStartScheduler）
*********************************************************************************************************
*/
void start_task_create(void)
{
    start_get_device_id();
    xTaskCreate(start_task_main, "start_task", START_STK_SIZE, NULL, START_TASK_PRIO, &StartTask_Handler);
}

/******************************************  (END OF FILE)  **********************************************/
