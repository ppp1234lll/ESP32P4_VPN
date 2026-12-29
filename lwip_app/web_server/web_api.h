/*
*********************************************************************************************************
*    函 数 名: Web REST API 路由与处理器接口
*    功能说明: web_api.h（LWIP/web_server REST JSON API 注册接口）
*    形    参: V1.0
*    返 回 值: REST API 路由注册与鉴权会话接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       新建文件（基于 IDF esp_http_server 与 JSON body 的 REST API）
*        V1.1    2026-12-28   --       导出 web_api_require_auth 供 web_param_api.c 共用登录会话
*        V1.2    2026-12-29   --       新增 web_api_password_strength_ok 密码强度校验接口（对齐参考 8~12 位含大小写字母和数字）
*********************************************************************************************************
*/
#ifndef __WEB_API_H_
#define __WEB_API_H_

#include "esp_http_server.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 向已启动的 httpd 实例注册全部 /api/... 路由（须在 httpd_start 成功后调用） */
esp_err_t web_api_register(httpd_handle_t server);

/* 清除当前登录会话令牌（服务停止或注销时调用） */
void web_api_session_clear(void);

/* 校验请求头 Authorization: Bearer <token>；失败时已向客户端回 401 JSON 并返回 false（默认密码未改时禁止业务操作） */
bool web_api_require_auth(httpd_req_t *req);

/* 校验登录密码格式：8~12 位可见字符，且同时包含小写字母、大写字母和数字（与参考例程正则一致） */
bool web_api_password_strength_ok(const char *pwd);

#ifdef __cplusplus
}
#endif

#endif /* __WEB_API_H_ */
/******************************************  (END OF FILE) **********************************************/
