/*
*********************************************************************************************************
*    函 数 名: 日志文件上传核心与有线/4G HTTP 传输层
*    功能说明: upload.c（合并参考工程 upload.c / upload_lwip.c / upload_gsm.c 并适配 ESP32-P4）
*    形    参: V1.2
*    返 回 值: 上传参数管理、注入 upload_http.c 的有线 BSD socket / 4G MIP 传输回调与后台任务
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-23   zb/zh    参考工程初始版本
*        V1.2    2026-12-26   --       移植 ESP32-P4：合并 upload/upload_lwip/upload_gsm；
*                                      有线改 BSD socket，4G 改 ml353 MIP(AT Socket) link 3
*        V1.3   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*        V1.4   2026-12-29   --       4G 通道改走 PPP+socket：ml353 处于 PPP 数据态时跳过 CGACT 兜底激活，
*                                     日志上传复用在线 PPP 开 socket（link 3）
*        V1.5   2026-12-29   --       有线/4G HTTP 上传统一改为 esp_http_client，移除自定义 socket
*                                     传输回调与 BSD socket，4G 通过 PPP 网卡绑定选路
*********************************************************************************************************
*/
#include "main.h"

static portMUX_TYPE s_upload_mux = portMUX_INITIALIZER_UNLOCKED;
#include "upload.h"
#include "upload_http.h"

#define UPLOAD_LWIP_TASK_PRIO       (9U)
#define UPLOAD_LWIP_TASK_STK        (8192U)
#define UPLOAD_GSM_TASK_PRIO        (9U)
#define UPLOAD_GSM_TASK_STK         (8192U)

static upload_param_t sg_uploadparam_t =
{
    .ip = {DEFALUT_UPLOAD_IP0, DEFALUT_UPLOAD_IP1, DEFALUT_UPLOAD_IP2, DEFALUT_UPLOAD_IP3},
    .port = DEFALUT_UPLOAD_PORT,
    .url = UPLOAD_DEFAULT_URL,
};

static TaskHandle_t s_upload_lwip_task = NULL;
static volatile uint8_t s_upload_lwip_exit_req = 0;
static TaskHandle_t s_upload_gsm_task = NULL;
static volatile uint8_t s_upload_gsm_exit_req = 0;

/* ======================== 上传参数管理 ======================== */

void upload_set_upload_addr(void)
{
    struct upload_addr *cfg = (struct upload_addr *)app_get_http_upload_function();
    if (cfg == NULL) return;
    memcpy(sg_uploadparam_t.ip, cfg->ip, 4);
    sg_uploadparam_t.port = cfg->port;
}

/*******************************************************************************************************
*    函 数 名: upload_set_upload_mode
*    功能说明: upload_set_upload_mode（业务接口实现）
*    形    参: mode
*    返 回 值: void
*******************************************************************************************************/
void upload_set_upload_mode(uint8_t mode)
{
    sg_uploadparam_t.mode = mode;
}

/*******************************************************************************************************
*    函 数 名: upload_get_mode_function
*    功能说明: upload_get_mode_function（业务接口实现）
*    形    参: 无
*    返 回 值: uint8_t
*******************************************************************************************************/
uint8_t upload_get_mode_function(void)
{
    return sg_uploadparam_t.mode;
}

void *upload_get_infor_function(void)
{
    return &sg_uploadparam_t;
}


/* ======================== 有线日志上传（esp_http_client） ======================== */

/*******************************************************************************************************
*    函 数 名: upload_lwip_file_function
*    功能说明: upload_lwip_file_function（业务接口实现）
*    形    参: 无
*    返 回 值: static int8_t
*******************************************************************************************************/
static int8_t upload_lwip_file_function(void)
{
    log_upload_bundle_t bundle;
    upload_http_request_t request = {0};
    int8_t ret;
    esp_netif_ip_info_t ip_info;

    upload_set_upload_addr();
    if (ethernet_get_ip(&ip_info) != ESP_OK || eth_get_network_cable_status() == 0U ||
        app_get_network_mode() == SERVER_MODE_GPRS) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        return UPLOAD_HTTP_ERR_NET;
    }

    ret = log_prepare_upload_function(&bundle);
    if (ret != LOG_OK) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        return UPLOAD_HTTP_ERR_FILE;
    }
    if (bundle.total_count == 0U) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        (void)log_upload_fail_function();
        return UPLOAD_HTTP_ERR_FILE;
    }

    request.upload_file_name = bundle.log_file_name;
    request.via_rndis = false;
    ret = upload_http_file_function(&request, NULL);
    upload_set_upload_mode(UPLOAD_MODE_NULL);

    if (ret == UPLOAD_HTTP_OK) {
        (void)log_upload_success_function();
    } else {
        (void)log_upload_fail_function();
    }
    return ret;
}

/*******************************************************************************************************
*    函 数 名: upload_lwip_task
*    功能说明: upload_lwip_task（业务接口实现）
*    形    参: pvParameters
*    返 回 值: static void
*******************************************************************************************************/
static void upload_lwip_task(void *pvParameters)
{
    (void)pvParameters;
    wdt_feed();
    (void)upload_lwip_file_function();
    upload_set_upload_mode(UPLOAD_MODE_NULL);
    s_upload_lwip_exit_req = 1;
    for (;;) {
        vTaskSuspend(NULL);
    }
}

/*******************************************************************************************************
*    函 数 名: upload_lwip_task_create
*    功能说明: upload_lwip_task_create（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void upload_lwip_task_create(void)
{
    if (upload_get_mode_function() != UPLOAD_MODE_LWIP) return;
    if (s_upload_lwip_exit_req || s_upload_lwip_task != NULL) return;

    if (xTaskCreate(upload_lwip_task, "upload_lwip", UPLOAD_LWIP_TASK_STK, NULL,
                    UPLOAD_LWIP_TASK_PRIO, &s_upload_lwip_task) != pdPASS) {
        s_upload_lwip_task = NULL;
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        (void)log_upload_fail_function();
    }
}

/*******************************************************************************************************
*    函 数 名: upload_lwip_delete
*    功能说明: upload_lwip_delete（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void upload_lwip_delete(void)
{
    TaskHandle_t h;
    if (s_upload_lwip_exit_req == 0) return;
    portENTER_CRITICAL(&s_upload_mux);
    h = s_upload_lwip_task;
    s_upload_lwip_task = NULL;
    s_upload_lwip_exit_req = 0;
    portEXIT_CRITICAL(&s_upload_mux);
    if (h != NULL) vTaskDelete(h);
}

/* ======================== 4G 日志上传（esp_http_client + PPP 网卡） ======================== */

/*******************************************************************************************************
*    函 数 名: upload_gsm_file_function
*    功能说明: upload_gsm_file_function（业务接口实现）
*    形    参: 无
*    返 回 值: static int8_t
*******************************************************************************************************/
static int8_t upload_gsm_file_function(void)
{
    log_upload_bundle_t bundle;
    upload_http_request_t request = {0};
    int8_t ret;
    int stat = 0;

    upload_set_upload_addr();
    if (ml353_get_registration(&stat) != ESP_OK || (stat != 1 && stat != 5) ||
        ml353_rndis_connect(15000) != ESP_OK || app_get_network_mode() == SERVER_MODE_LWIP) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        return UPLOAD_HTTP_ERR_NET;
    }

    ret = log_prepare_upload_function(&bundle);
    if (ret != LOG_OK) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        return UPLOAD_HTTP_ERR_FILE;
    }
    if (bundle.total_count == 0U) {
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        (void)log_upload_fail_function();
        return UPLOAD_HTTP_ERR_FILE;
    }

    request.upload_file_name = bundle.log_file_name;
    request.via_rndis = true;
    ret = upload_http_file_function(&request, NULL);
    upload_set_upload_mode(UPLOAD_MODE_NULL);

    if (ret == UPLOAD_HTTP_OK) {
        (void)log_upload_success_function();
    } else {
        (void)log_upload_fail_function();
    }
    return ret;
}

/*******************************************************************************************************
*    函 数 名: upload_gsm_task
*    功能说明: upload_gsm_task（业务接口实现）
*    形    参: pvParameters
*    返 回 值: static void
*******************************************************************************************************/
static void upload_gsm_task(void *pvParameters)
{
    (void)pvParameters;
    wdt_feed();
    (void)upload_gsm_file_function();
    upload_set_upload_mode(UPLOAD_MODE_NULL);
    s_upload_gsm_exit_req = 1;
    for (;;) {
        vTaskSuspend(NULL);
    }
}

/*******************************************************************************************************
*    函 数 名: upload_gsm_task_create
*    功能说明: upload_gsm_task_create（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void upload_gsm_task_create(void)
{
    if (upload_get_mode_function() != UPLOAD_MODE_GPRS) return;
    if (s_upload_gsm_exit_req || s_upload_gsm_task != NULL) return;

    if (xTaskCreate(upload_gsm_task, "upload_gprs", UPLOAD_GSM_TASK_STK, NULL,
                    UPLOAD_GSM_TASK_PRIO, &s_upload_gsm_task) != pdPASS) {
        s_upload_gsm_task = NULL;
        upload_set_upload_mode(UPLOAD_MODE_NULL);
        (void)log_upload_fail_function();
    }
}

/*******************************************************************************************************
*    函 数 名: upload_gsm_delete
*    功能说明: upload_gsm_delete（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void upload_gsm_delete(void)
{
    TaskHandle_t h;
    if (s_upload_gsm_exit_req == 0) return;
    portENTER_CRITICAL(&s_upload_mux);
    h = s_upload_gsm_task;
    s_upload_gsm_task = NULL;
    s_upload_gsm_exit_req = 0;
    portEXIT_CRITICAL(&s_upload_mux);
    if (h != NULL) vTaskDelete(h);
}

/******************************************  (END OF FILE) **********************************************/
