/*
*********************************************************************************************************
*    函 数 名: OTA HTTP 传输接口声明
*    功能说明: update_http.h（基于 ESP-IDF 内置 esp_http_client 组件）
*    形    参: V2.1
*    返 回 值: OTA 升级 HTTP 请求与业务解析接口（info.txt/crc.bin 模式 + 标准 Demo.bin URL 流式拉取）
*    修改记录 :
*        V1.0    2026-12-26   --       OTA HTTP 传输接口声明；补 stdint.h、lwip/ip_addr.h 头文件
*        V2.0    2026-12-29   --       移除手写 HTTP 组包/响应解析回调声明，统一由 esp_http_client 承载
*        V2.1    2027-01-01   --       http_update_get_crc_bin_file_data 明确为“下载当前单块（供重试调用）”语义；
*                                     新增 http_update_url_bin_download 直接流式拉取标准 Demo.bin
*********************************************************************************************************
*/
#ifndef _UPDATE_HTTP_H_
#define _UPDATE_HTTP_H_

#include <stdint.h>
#include <stdbool.h>

#include "lwip/ip_addr.h"

/* http 升级步骤信息 */
struct IAPStruct
{
    /* 更新的 version */
    char update_version[64];
    char update_url[256];

    /* 提取的更新信息 */
    char http_host[64];         /* 服务器 ip 或域名 */
    unsigned short http_port;
    char http_url[128];         /* crc.bin 文件路径 */

    uint32_t crcfile_length;    /* CRC 文件大小(块大小的整数倍) */
    uint16_t section_total;     /* 文件分包个数 */
    uint16_t section_len;       /* 每包的实际数据(去掉校验 2 字节)大小 */
    uint16_t section_current;   /* 当前包计数 */
};

extern struct IAPStruct sg_http_update_param;

/* 统一 HTTP 请求（via_rndis: false=有线/eth，true=绑定 4G RNDIS 网卡） */
int http_update_get_info_txt(bool via_rndis, ip_addr_t *server_ipaddr, uint16_t server_port);
int http_update_get_crc_bin_file_size(bool via_rndis);
/* 下载并写入“当前 section_current 这一块”：0 本块成功（计数已加 1）；1 CRC 错可重试；-1 网络错可重试；-2 致命错误 */
int http_update_get_crc_bin_file_data(bool via_rndis);
/* 直接流式拉取标准 Demo.bin 到下一个 OTA 分区；0 已校验并设置启动分区（调用方随后重启），负值失败并已中止会话 */
int http_update_url_bin_download(const char *url, bool via_rndis);

/* 业务解析 */
int http_update_chack_version(void);
int http_update_get_url(void);
int http_update_get_crc_bin_size(unsigned int *file_size);
int http_update_parse_crc_bin_data(void);

/* 公共升级结果处理 */
void http_update_success_reboot(void);
void http_update_failed(void);
void http_update_clear_param(void);

#endif
/******************************************  (END OF FILE) **********************************************/
