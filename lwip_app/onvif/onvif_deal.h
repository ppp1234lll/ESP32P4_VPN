/*
*********************************************************************************************************
*    函 数 名: ONVIF 业务命令与响应解析接口
*    功能说明: onvif_deal.h
*    形    参: V1.0
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植参考 onvif_deal.h（Get_Str_Between 增加输出容量参数防溢出）
*********************************************************************************************************
*/
#ifndef __ONVIF_DEAL_H
#define __ONVIF_DEAL_H

#include <stdint.h>
#include <stddef.h>
#include <lwip/sockets.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TCP_RX_BUFSIZE      4000
#define RX_ONE_MAX_BUF      512

#define Get_ALL_FUNCTION        "GetCapabilities"
#define Get_DEVICE_INFO         "GetDeviceInformation"
#define Get_HOST_NAME           "GetHostname"
#define Get_NETWORK_INTER       "GetNetworkInterfaces"
#define Get_NETWORK_DNS         "GetDNS"
#define Get_NETWORK_GATEWAY     "GetNetworkDefaultGateway"
#define Get_NETWORK_PROTOCOL    "GetNetworkProtocols"
#define Get_SCOPES              "GetScopes"
#define Get_SERVICE             "GetServices"
#define Get_DATE_TIME           "GetSystemDateAndTime"
#define Get_USER_INFO           "GetUsers"
#define Get_OSD_INFO            "GetOSDs"
#define Get_CONFIG_TOKEN        "GetVideoSourceConfigurations"
#define Set_DATE_TIME           "SetSystemDateAndTime"
#define DEVICE_REBOOT           "SystemReboot"

typedef struct
{
    char admin[16];
    char passwd[20];
} Onvif_Login_t;

typedef struct
{
    char manufacturer[32];
    char models[32];
    char fire_version[40];
    char serial_num[40];
    char hardware_id[16];
} IPC_device_info_t;

typedef struct
{
    uint16_t ip6[5];
    uint8_t ip[4];
    uint8_t netmask[4];
    uint16_t port;
    uint8_t gateway[4];
    uint8_t mac[6];
} IPC_network_info_t;

typedef struct
{
    uint32_t timess;
    int year;
    int mon;
    int day;
    int hour;
    int min;
    int sec;
} Onvif_Time_t;

typedef struct
{
    char    config_token[30];
    char    name[128];
} Onvif_OSD_Param_t;

typedef struct
{
    Onvif_Login_t login;
    IPC_device_info_t device;
    IPC_network_info_t network;
    Onvif_Time_t times;
    Onvif_OSD_Param_t OSD_info;
} IPC_Param_t;

extern IPC_Param_t sg_ipc_param;
extern Onvif_OSD_Param_t osd_params;

int     onvif_send(int sock_t, char *onvif_cmd, uint8_t sort, char *ip, int port, uint8_t brand);
int     onvif_tcp_client_rev(int sockfd, char *recv_buf);
int     ONVIF_IPC_ChkData_FUN(char *data);
int     Get_Str_Between(char *pcBuf, char *pcRes, const char *begin, const char *end, size_t res_cap);

int     ONVIF_IPC_Token_API(int socket_t, char *ip, int port, uint8_t brand);
int     Get_IPC_Config_Token(char *buf);
int     ONVIF_IPC_OSD_API(int socket_t, char *ip, int port, uint8_t brand);
int     Get_IPC_OSD_Info(char *buf);

void   *onvif_get_osd_param_function(void);
void    onvif_param_clear(void);
void    onvif_get_token_function(char *buff);
uint32_t onvif_get_times(void);
void    onvif_set_times(uint32_t timess);

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
