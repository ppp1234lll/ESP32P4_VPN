/*
*********************************************************************************************************
*    函 数 名: ONVIF 业务命令与响应解析
*    功能说明: onvif_deal.c（移植自参考工程 onvif_deal.c，提供 Token/OSD 查询与 SOAP 响应解析）
*    形    参: V1.0
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植到 LWIP/onvif：去掉 .RAM_D1 段属性；修复参考 ONVIF_IPC_OSD_API
*                                     对静态缓冲 onvif_tcp_recv_buff 误调用 myfree 释放的致命堆破坏问题；
*                                     增加 Get_Str_Between 容量参数与 strstr NULL 保护；补齐头文件 extern 声明的
*                                     onvif_tcp_client_rev / onvif_param_clear / onvif_get_times / onvif_set_times
*********************************************************************************************************
*/
#include "main.h"
#include "esp_log.h"
#include "onvif_deal.h"
#include "onvif_agree.h"
#include "onvif_digest.h"

static const char *TAG = "onvif_deal";

#define ONVIF_DEBUG     0

IPC_Param_t sg_ipc_param;
Onvif_OSD_Param_t osd_params;

static char onvif_tcp_recv_buff[TCP_RX_BUFSIZE];
static uint32_t s_onvif_times = 0;

/*
*********************************************************************************************************
*    函 数 名: onvif_recv_http_response
*    功能说明: 阻塞接收首片响应（依赖 socket SO_RCVTIMEO），再以非阻塞方式收齐后续分片
*    形    参: socket_t-套接字 rcvData-缓冲 cap-容量
*    返 回 值: 接收总字节数（<=0 表示未收到）
*********************************************************************************************************
*/
static int onvif_recv_http_response(int socket_t, char *rcvData, size_t cap)
{
    if (rcvData == NULL || cap < 2) return -1;
    memset(rcvData, 0, cap);
    vTaskDelay(pdMS_TO_TICKS(200));

    int total_len = 0;
    int ret = (int)recv(socket_t, rcvData, (int)(cap - 1), 0);
    if (ret > 0) {
        total_len += ret;
        while (total_len < (int)(cap - 1)) {
            ret = (int)recv(socket_t, rcvData + total_len, (int)(cap - 1 - total_len), MSG_DONTWAIT);
            if (ret > 0) total_len += ret;
            else break;
        }
    }
    rcvData[total_len] = '\0';
    return total_len;
}

int onvif_send(int sock_t, char *onvif_cmd, uint8_t sort, char *ip, int port, uint8_t brand)
{
    if (onvif_cmd == NULL || ip == NULL) return -1;
    char *onvif_send_data = (char *)calloc(1, 1800);
    if (onvif_send_data == NULL) return -1;

    int str_len = onvif_agreement_create(onvif_send_data, onvif_cmd, ip, port, sort, brand);
    int ret = 0;
    if (str_len > 0) {
        int sent = send(sock_t, onvif_send_data, str_len, 0);
        ret = (sent == str_len) ? 0 : -1;
    }
    free(onvif_send_data);
    return ret;
}

int ONVIF_IPC_GetParam_FUN(char *data, char *sStr, char *param)
{
    if (data == NULL || sStr == NULL || param == NULL) return -1;
    char *str = strstr(data, sStr);
    if (!str) return -1;
    if (sscanf(str, "%*[^>]>%255[^</]", param) != 1) return -1;
    return 0;
}

int ONVIF_IPC_ChkData_FUN(char *data)
{
    if (data == NULL) return -1;
    char *str = strstr(data, "HTTP/1.1 200 OK");
    if (str == NULL) {
        char buf[100] = {0};
        Get_Str_Between(data, buf, "<env:Text xml:lang=\"en\">", "</env:Text>", sizeof(buf));
        if (ONVIF_DEBUG && buf[0]) ESP_LOGI(TAG, "ONVIF fault: %s", buf);
        return -1;
    }
    return 0;
}

int Get_Str_Between(char *pcBuf, char *pcRes, const char *begin, const char *end, size_t res_cap)
{
    if (pcBuf == NULL || pcRes == NULL || begin == NULL || end == NULL || res_cap == 0) return -1;
    char *pcBegin = strstr(pcBuf, begin);
    char *pcEnd = strstr(pcBuf, end);
    if (pcBegin == NULL || pcEnd == NULL || pcBegin > pcEnd) return -1;

    pcBegin += strlen(begin);
    if (pcBegin > pcEnd) return -1;
    size_t n = (size_t)(pcEnd - pcBegin);
    if (n >= res_cap) n = res_cap - 1;
    memcpy(pcRes, pcBegin, n);
    pcRes[n] = '\0';
    return 0;
}

int ONVIF_IPC_Token_API(int socket_t, char *ip, int port, uint8_t brand)
{
    char *rcvData = onvif_tcp_recv_buff;
    onvif_send(socket_t, Get_CONFIG_TOKEN, 1, ip, port, brand);
    if (onvif_recv_http_response(socket_t, rcvData, TCP_RX_BUFSIZE) <= 0) return -1;
    return Get_IPC_Config_Token(rcvData);
}

int Get_IPC_Config_Token(char *buf)
{
    char token[30] = {0};
    char *str_data = NULL;

    if (ONVIF_IPC_ChkData_FUN(buf) != 0) return -1;
    str_data = strstr(buf, "GetVideoSourceConfigurationsResponse");
    if (str_data == NULL) return -2;
    str_data = strstr(str_data, "token");
    if (str_data == NULL) return -2;

    if (Get_Str_Between(str_data, token, "=\"", "\">", sizeof(token)) < 0) return -2;
    snprintf(sg_ipc_param.OSD_info.config_token, sizeof(sg_ipc_param.OSD_info.config_token), "%s", token);
    return 0;
}

int ONVIF_IPC_OSD_API(int socket_t, char *ip, int port, uint8_t brand)
{
    char *rcvData = onvif_tcp_recv_buff;
    onvif_send(socket_t, Get_OSD_INFO, 1, ip, port, brand);
    if (onvif_recv_http_response(socket_t, rcvData, TCP_RX_BUFSIZE) <= 0) return -1;
    /* 注意：rcvData 为静态缓冲区，禁止 free */
    return Get_IPC_OSD_Info(rcvData);
}

int Get_IPC_OSD_Info(char *buf)
{
    char osd_name[128] = {0};
    char *str_buff = NULL;

    if (ONVIF_IPC_ChkData_FUN(buf) != 0) return -1;

    if (strcmp(sg_ipc_param.device.manufacturer, "Tiandy Tech") == 0) {
        str_buff = strstr(buf, "<tt:PlainText>");
        if (str_buff != NULL) str_buff = strstr(str_buff + 14, "<tt:PlainText>");
    } else {
        str_buff = strstr(buf, "<tt:PlainText>");
    }

    if (str_buff != NULL && sscanf(str_buff, "<tt:PlainText>%127[^<]</tt:PlainText>", osd_name) == 1) {
        snprintf(sg_ipc_param.OSD_info.name, sizeof(sg_ipc_param.OSD_info.name), "%s", osd_name);
        snprintf(osd_params.name, sizeof(osd_params.name), "%s", osd_name);
        return 0;
    }
    return -2;
}

void *onvif_get_osd_param_function(void)
{
    return &sg_ipc_param.OSD_info;
}

void onvif_get_token_function(char *buff)
{
    if (buff == NULL) return;
    strcpy(buff, sg_ipc_param.OSD_info.config_token);
}

int onvif_tcp_client_rev(int sockfd, char *recv_buf)
{
    if (recv_buf == NULL) return -1;
    return onvif_recv_http_response(sockfd, recv_buf, TCP_RX_BUFSIZE);
}

void onvif_param_clear(void)
{
    memset(&sg_ipc_param, 0, sizeof(sg_ipc_param));
    memset(&osd_params, 0, sizeof(osd_params));
}

uint32_t onvif_get_times(void)
{
    return s_onvif_times;
}

void onvif_set_times(uint32_t timess)
{
    s_onvif_times = timess;
}

/******************************************  (END OF FILE) **********************************************/
