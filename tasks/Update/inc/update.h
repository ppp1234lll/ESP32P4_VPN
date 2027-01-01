/*
*********************************************************************************************************
*    函 数 名: OTA 升级模式、流式会话与任务控制接口声明
*    功能说明: update.h
*    形    参: V1.2
*    返 回 值: OTA 升级模式、流式固件写入、URL 拉取、进度查询与任务控制接口（有线 / 4G RNDIS / 本机 Web 上传）
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-26   --       OTA 升级模式与任务控制接口声明（支持有线与 4G MIP）
*        V1.1    2026-12-31   --       新增 update_ota_write_chunk/update_ota_abort/update_ota_finish_and_reboot
*                                     声明（原放在 tasks/port/biz_compat.h 的 OTA 直写钩子）
*        V1.2    2027-01-01   --       补齐可用 OTA 能力：新增流式直写会话（Web 上传标准 Demo.bin）、HTTP URL
*                                     直接拉取 Demo.bin（UPDATE_MODE_URL）、统一后台 worker 与取消/进度查询接口
*********************************************************************************************************
*/
#ifndef _UPDATE_H_
#define _UPDATE_H_

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#define UPDATE_MODE_NULL 0
#define UPDATE_MODE_LWIP 1
#define UPDATE_MODE_GPRS 2
#define UPDATE_MODE_URL   3     /* HTTP URL 直接拉取标准 Demo.bin（流式写 Flash，无需 CRC 分包） */
#define UPDATE_MODE_LOCAL 4     /* 本地 Web 上传标准 Demo.bin（httpd 会话直写 Flash） */

#define UPDATE_NETWORK_CNT (6) // 网络连接次数

// 升级状态（NVS boot_ota 持久化标记，供开机后平台回复）
typedef enum
{
    UPDATE_NONE = 0,
    UPDATE_SUCCESS = 1,
    UPDATE_FAILED = 2,
} update_status_t;

/* OTA 实时运行状态（update_progress_t.state） */
#define UPDATE_RUN_IDLE     0U
#define UPDATE_RUN_RUNNING  1U
#define UPDATE_RUN_SUCCESS  2U
#define UPDATE_RUN_FAILED   3U

/* OTA 错误码（update_progress_t.error_code / GET /api/ota error_code） */
#define UPDATE_ERR_NONE     0U
#define UPDATE_ERR_BUSY     1U
#define UPDATE_ERR_NET      2U
#define UPDATE_ERR_HTTP     3U
#define UPDATE_ERR_SIZE     4U
#define UPDATE_ERR_CRC      5U
#define UPDATE_ERR_WRITE    6U
#define UPDATE_ERR_VERIFY   7U
#define UPDATE_ERR_URL      8U
#define UPDATE_ERR_CANCEL   9U
#define UPDATE_ERR_FORMAT   10U
#define UPDATE_ERR_INTERNAL 11U

/* OTA 实时进度与结果快照 */
typedef struct
{
    uint8_t mode;            /* 0=空闲，1~4 同 UPDATE_MODE_* */
    uint8_t state;           /* UPDATE_RUN_* */
    uint8_t channel_rndis;   /* 1=4G RNDIS 拉取通道，0=有线/本机通道 */
    uint8_t error_code;      /* UPDATE_ERR_* */
    uint32_t written_bytes;  /* 已写入目标 OTA 分区的固件字节数 */
    uint32_t total_bytes;    /* 预期固件总字节数（流式未知长度时为 0） */
    uint8_t percent;         /* 0~100 */
    char message[64];        /* 当前阶段或失败原因简述 */
} update_progress_t;

// 开机升级参数
struct BOOT_UPDATE_PARAM
{
    unsigned int is_update;     // true:需要升级, false:无需升级
    unsigned int section_size;  // 每包的实际数据(去掉校验2字节)大小
    unsigned int section_count; // 总包数
    unsigned int update_status; // 升级状态
};

/* 供外部调用 */
typedef struct
{
    uint8_t mode;            // 0-不更新 1-通过LWIP更新 2-通过GPRS更新 3-URL拉取 4-本地上传
    uint8_t ip[4];           // 更新服务器地址
    uint32_t port;           // 更新服务器端口
    struct {
        uint8_t state;         // 状态
        uint8_t connect;       // 连接
    } tcp_t;

    struct {
        uint8_t connect;
    } gprs_t;
} update_param_t;

/* 初始化 OTA 模块（创建互斥锁、初始化进度快照，含可选回滚标记确认）；幂等 */
void update_init(void);

/* 平台 OTA 命令 / Web 传统入口共用的模式接口：设置非 0 模式会立即创建后台升级任务 */
void update_status_detection(void);
void update_set_update_addr(void);   /* 每次更新前从系统配置同步 IP、端口 */
void update_set_update_mode(uint8_t mode);
uint8_t update_get_mode_function(void);
void *update_get_infor_data_function(void);

/* 启动后台 OTA 任务（返回 ESP_OK 表示已成功启动，非 ESP_OK 原因可参见 update_get_progress 或返回码） */
esp_err_t update_start_server_ota(uint8_t mode);                     /* mode=UPDATE_MODE_LWIP/GPRS：info.txt + crc.bin 服务器模式 */
esp_err_t update_start_url_ota(const char *url, bool via_rndis);     /* 从 http:// URL 直接流式下载标准 Demo.bin */

/* 请求取消当前后台 OTA 或本地上传会话（在下一个数据块边界安全中止，不影响当前运行固件） */
void update_request_cancel(void);
bool update_ota_is_cancelled(void);
bool update_is_busy(void);                                         /* OTA 任务运行中或流式写会话打开中返回 true */

/* 通用流式直写会话（所有写入均进入 esp_ota_get_next_update_partition，失败不触碰当前启动分区） */
esp_err_t update_ota_begin_stream(size_t expected_size, uint8_t mode, bool via_rndis);
esp_err_t update_ota_write_stream(const uint8_t *data, size_t len);
esp_err_t update_ota_end_stream(bool set_boot);
void update_ota_report_error(uint8_t err_code, const char *msg);
void update_get_progress(update_progress_t *out);

/* 兼容原有有线/无线 OTA 任务接口（内部统一转 update_start_server_ota，任务结束自清理） */
void update_lwip_task_create(void);
void update_lwip_delete(void);
uint8_t update_lwip_is_running(void);
void update_gsm_task_create(void);
void update_gsm_delete(void);
uint8_t update_gsm_is_running(void);

void update_read_boot_param(struct BOOT_UPDATE_PARAM *boot_update_param);
void update_write_boot_param(struct BOOT_UPDATE_PARAM *boot_update_param);

/* HTTP OTA 直写 Flash 接口（esp_ota 封装，供 update_http.c 调用） */
int  update_ota_write_chunk(const uint8_t *data, uint32_t section_index, uint32_t section_len);
void update_ota_abort(void);
void update_ota_finish_and_reboot(uint16_t section_total, uint16_t section_len) __attribute__((noreturn));

#endif
/******************************************  (END OF FILE) **********************************************/
