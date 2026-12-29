/*
*********************************************************************************************************
*    函 数 名: ONVIF HTTP/SOAP 报文封装接口
*    功能说明: onvif_agree.h
*    形    参: V1.0
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植参考 onvif_agree.h（rtc_time_t 取自 biz_sys.h）
*********************************************************************************************************
*/
#ifndef __ONVIF_AGREE_H
#define __ONVIF_AGREE_H

#include <stdint.h>
#include "biz_sys.h"

#define IPC_USER_NAME   "admin"
#define IPC_PASSWORD    "TESTfnwlw"
#define IPC_PASSWORD2   "11111111zm"

int onvif_http_head(char *buf, char *ip, int port, char *onvif_cmd, int xml_len, uint8_t sort, uint8_t brand);
int onvif_xml(char *buf, char *user_name, char *password, char *onvif_cmd, uint8_t sort, uint8_t brand);
int onvif_agreement_create(char *buf, char *onvif_cmd, char *ip, int port, uint8_t sort, uint8_t brand);
int onvif_time_str_create(char *buff);
void onvif_get_set_times(rtc_time_t *time_t);

#endif
/******************************************  (END OF FILE) **********************************************/
