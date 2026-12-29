/*
*********************************************************************************************************
*    函 数 名: ONVIF / 品牌私有 UDP 摄像机发现接口
*    功能说明: onvif.h（参考 onvif.h 适配 ESP32-P4：支持海康 37020、大华 5050/37810/37820/8087、宇视、标准 ONVIF 3702）
*    形    参: V1.0
*    返 回 值: ONVIF 类型与函数声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植参考 onvif.h，IPC_Info_t 与原 biz_compat.h 兼容（新增尾部 ipc_protocol_status）
*********************************************************************************************************
*/
#ifndef __ONVIF_H
#define __ONVIF_H

#include <stdint.h>
#include "lwip_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LOCAL_MULTICAST_PROT        56000           /* 本机组播端口号 */
#define MULTICAST_ADDR              "239.255.255.250"
#define MULTICAST_PROT              3702
#define HIKVISION_MULTICAST_PROT    37020

#define DAHUA_MULTICAST_ADDR1       "239.255.255.251"
#define DAHUA_MULTICAST_ADDR2       "255.255.255.255"
#define DAHUA_MULTICAST_PROT1       5050
#define DAHUA_MULTICAST_PROT2       37810
#define DAHUA_MULTICAST_PROT3       37820
#define DAHUA_MULTICAST_PROT4       8087

#define UNW_MULTICAST_ADDR          "255.255.255.255"
#define UNW_MULTICAST_PROT          3702

#define ONVIF_TX_BUFSIZE            1500
#define ONVIF_RX_BUFSIZE            4000

#define IPC_NUM_MAX                 10              /* IPC 搜索缓存最大个数 */

typedef enum
{
    HIKVISION_P = 0,
    DAHUA_P,
    UNW_P,
    ONVIF_P,
    IPC_PROTOCOL_END
} ipc_protocol_t;    /* 搜索协议阶段 */

typedef enum
{
    HIKVISION = 0,
    DAHUA,
    UNW,
    KEDACOM,        /* 科达 */
    JOVISION,       /* 中维世纪 */
} ipc_brand_t;

/* ipcInfo.search_flag 位标志（注意与 eth.h 的 ETH_ONVIF_* 状态枚举区分） */
#define ONVIF_START     ((uint8_t)0x01)             /* 开始搜索 */
#define ONVIF_INIT      ((uint8_t)0x02)             /* 初始化 */
#define ONVIF_END       ((uint8_t)0x80)             /* 搜索结束 */

typedef struct
{
    uint8_t brand;
    uint8_t ip[4];
    uint8_t mac[6];
    char     model[32];
    char     osd[128];
} ipc_t;

typedef struct
{
    uint8_t search_flag;        /* 搜索标志位（ONVIF_INIT / ONVIF_START / ONVIF_END） */
    uint8_t ipc_num;            /* 搜索到的数量 */
    ipc_t   ipc_param[IPC_NUM_MAX];
    uint16_t onvif_times;
    ipc_protocol_t ipc_protocol_status;
} IPC_Info_t;

unsigned char onvif_init(void);
void    onvif_udp_start(void);
void    onvif_udp_stop(void);
void    onvif_udp_delete(void);             /* 在 eth 任务上下文同步回收已停止的 ONVIF UDP 任务 */
void    onvif_udp_request_reset(void);      /* 请求重启/停止 ONVIF UDP 搜索 */
uint8_t onvif_udp_get_state(void);          /* LWIP_UDP_NO_CONNECT/INIT/CONNECT */
uint8_t onvif_udp_is_running(void);
void    onvif_udp_set_state(uint8_t state);

int     ONVIF_IPC_Send_API(int sockfd, char *data, int len, char *ip, int port);
int     ONVIF_IPC_Search_API(int sockfd, char *ip, int port);
int     HIKVISION_IPC_Search_API(int sockfd, char *ip, int port);
int     DAHUA_IPC_Search_API(int sockfd, char *ip, int port);
int     ONVIF_IPC_Recv_API(int sockfd, uint8_t cmd);
int     ONVIF_IPC_Bind_API(int sockfd, int port);
int     ONVIF_Search_API(int sockfd);
void    ONVIF_IPC_NET_Detection_API(void);
void    onvif_search_timer_function(void);
void    onvif_save_ipc_info(char *ip, uint8_t id);

void    onvif_set_search_flag(uint8_t flag);
uint8_t onvif_get_search_flag(void);
uint8_t onvif_get_ipc_num(void);
int8_t  onvif_match_camera_ip(uint8_t *ip);
int8_t  onvif_match_ip(uint8_t *ip1, uint8_t *ip2);
void    onvif_get_ipc_appoint_ip(char *buf, uint8_t id);
void    onvif_get_ipc_mac_info(char *buff, uint8_t *mac, uint8_t cmd);
void    onvif_get_ipc_model_info(char *buff, char *string, uint8_t cmd);
void    onvif_get_ipc_brand_info(char *buff, uint8_t *brand, uint8_t cmd);
void    onvif_get_ipc_param_info(char *buff, uint8_t *mac, char *model, uint8_t *brand, uint8_t cmd);
void    onvif_search_start_function(void);

IPC_Info_t *onvif_get_ipc_param(void);

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
