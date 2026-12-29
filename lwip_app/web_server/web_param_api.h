/*
*********************************************************************************************************
*    函 数 名: Web 全参数对齐接口头文件
*    功能说明: web_param_api.h（与单片机参考工程 index.shtml 的 21 个业务页参数一一对应的 REST 接口）
*    形    参: V1.0
*    返 回 值: 路由注册接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       新建文件：按参考 var model 页签/字段键名提供 GET /api/mcu/page、
*                                     POST /api/mcu/cmd、GET /api/mcu/photo.jpg 三条 REST 路由
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef __WEB_PARAM_API_H_
#define __WEB_PARAM_API_H_

#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 注册全参数对齐接口路由（须 local_web_start 在 httpd_start 成功后调用） */
esp_err_t web_param_api_register(httpd_handle_t server);

#ifdef __cplusplus
}
#endif

#endif /* __WEB_PARAM_API_H_ */
/******************************************  (END OF FILE) **********************************************/
