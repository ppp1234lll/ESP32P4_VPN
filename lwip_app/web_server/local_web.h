/*
*********************************************************************************************************
*    模块名称: 本地 Web 配置与状态服务（esp_http_server）
*    修改记录 :
*        V1.0    2026-12-26   --       本地配置 Web 服务接口声明
*        V1.1    2026-12-28   --       随 local_web.c 迁入 LWIP/web_server 目录，接口签名不变
*        V1.2    2026-12-28   --       实现升级为嵌入式静态资源 + REST JSON API（web_api.c），头文件接口保持不变
*********************************************************************************************************
*/
#ifndef LOCAL_WEB_H
#define LOCAL_WEB_H

#include "esp_err.h"
#include <stdbool.h>

esp_err_t local_web_start(void);
void local_web_stop(void);
bool local_web_is_running(void);

#endif /* LOCAL_WEB_H */
/******************************************  (END OF FILE) **********************************************/
