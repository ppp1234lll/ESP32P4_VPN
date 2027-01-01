/*
*********************************************************************************************************
*    函 数 名: 上传 HTTP 传输接口声明
*    功能说明: upload_http.h（基于 ESP-IDF 内置 esp_http_client 组件）
*    形    参: V2.0
*    返 回 值: 上传 HTTP 传输接口声明
*    修改记录 :
*        V1.0    2026-12-26   --       上传 HTTP 传输接口声明；补 stdint.h 自包含保护
*        V2.0    2026-12-29   --       移除自定义 socket 回调接口，改由 via_rndis 选择输出网卡
*        V2.1    2026-12-31   --       新增 upload_http_source_t 通用数据源回调与 upload_http_file_function_ex()，
*                                      支持日志以外的文件（如 USB 摄像头抓拍 JPEG）按同一三步分片接口上传
*********************************************************************************************************
*/
#ifndef _UPLOAD_HTTP_H_
#define _UPLOAD_HTTP_H_

#include <stdint.h>
#include <stdbool.h>

/*
*********************************************************************************************************
*    HTTP 分片文件上传模块
*    协议流程: /fnwlw/oss/log/upload/start -> /fnwlw/oss/log/upload/chunk -> /fnwlw/oss/log/upload/finish
*    断点续传: 同一 uploadId 下按 chunkIndex 续传，失败分片自动重试
*********************************************************************************************************
*/

/* HTTP 文件上传返回值 */
#define UPLOAD_HTTP_OK                    ((int8_t)0)   /* 成功 */
#define UPLOAD_HTTP_ERR_PARAM             ((int8_t)-21) /* 参数错误 */
#define UPLOAD_HTTP_ERR_LINK              ((int8_t)-22) /* 链路类型无效 */
#define UPLOAD_HTTP_ERR_RESOLVE           ((int8_t)-23) /* 域名解析失败 */
#define UPLOAD_HTTP_ERR_CONNECT           ((int8_t)-24) /* 连接失败 */
#define UPLOAD_HTTP_ERR_FILE              ((int8_t)-25) /* 文件操作失败 */
#define UPLOAD_HTTP_ERR_SEND              ((int8_t)-26) /* 发送失败 */
#define UPLOAD_HTTP_ERR_RESPONSE          ((int8_t)-27) /* 应答解析失败 */
#define UPLOAD_HTTP_ERR_STATUS            ((int8_t)-28) /* HTTP 状态码非 2xx */
#define UPLOAD_HTTP_ERR_NET               ((int8_t)-29) /* 网络不可用 */

/* 分片上传 API 路径 */
#define UPLOAD_HTTP_PATH_START            "/fnwlw/oss/log/upload/start"
#define UPLOAD_HTTP_PATH_CHUNK            "/fnwlw/oss/log/upload/chunk"
#define UPLOAD_HTTP_PATH_FINISH           "/fnwlw/oss/log/upload/finish"

#define UPLOAD_HTTP_CHUNK_SIZE            1024U /* 单分片最大字节数 */
#define UPLOAD_HTTP_UPLOAD_ID_MAX         64U   /* 开始上传返回 uploadId 最大长度 */
#define UPLOAD_HTTP_QUERY_PATH_MAX        384U  /* start 接口 query 路径缓冲 */

#define UPLOAD_HTTP_FINISH_MD5_DISABLE    0U    /* finish 不带 md5(默认) */
#define UPLOAD_HTTP_FINISH_MD5_ENABLE     1U    /* finish 携带 md5 校验 */

/* HTTP 上传请求参数 */
typedef struct
{
    const char *upload_file_name;  /* 上传日志文件名(必填,来自 log.c) */
    const char *log_type;          /* 日志类型,NULL 时默认 SYSTEM */
    uint8_t finish_md5_enable;     /* finish 是否携带 md5,默认 UPLOAD_HTTP_FINISH_MD5_DISABLE */
    bool via_rndis;                  /* true=绑定 4G PPP 网卡，false=默认有线网卡 */
} upload_http_request_t;

/*
*********************************************************************************************************
*    函 数 名: upload_http_file_function
*    功能说明: 执行三步分片上传(基于 esp_http_client)，详见 upload_http.c。
*    形    参: request 上传请求; http_status_code 输出最近一次 HTTP 状态码(可为 NULL)
*    返 回 值: UPLOAD_HTTP_OK 或错误码。
*********************************************************************************************************
*/
int8_t upload_http_file_function(const upload_http_request_t *request,
                                 int *http_status_code);

/* 自定义上传数据源回调（用于照片等非日志文件；返回 0 成功，非 0 失败） */
typedef struct
{
    int8_t (*open)(void);                                        /* 打开数据源 */
    int8_t (*read)(uint8_t *buf, uint32_t size, int *read_len);  /* 顺序读取最多 size 字节，实际长度写入 read_len */
    void (*close)(void);                                         /* 关闭并释放数据源 */
    uint32_t (*size)(void);                                      /* 获取数据源总字节数 */
} upload_http_source_t;

/*
*********************************************************************************************************
*    函 数 名: upload_http_file_function_ex
*    功能说明: 通用 HTTP 三步分片上传入口；source 为 NULL 时上传日志明文流（等同 upload_http_file_function），
*              否则使用自定义数据源（内部带互斥锁，与日志上传任务并发调用不会互相覆盖上下文）
*    形    参: request 上传请求（含 via_rndis 选路）；source 自定义数据源（可为 NULL）；
*              http_status_code 输出最近一次 HTTP 状态码（可为 NULL）
*    返 回 值: UPLOAD_HTTP_OK 成功，其他为错误码
*********************************************************************************************************
*/
int8_t upload_http_file_function_ex(const upload_http_request_t *request,
                                    const upload_http_source_t *source,
                                    int *http_status_code);

#endif
/******************************************  (END OF FILE) **********************************************/
