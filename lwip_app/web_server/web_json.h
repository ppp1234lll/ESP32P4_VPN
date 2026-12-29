/*
*********************************************************************************************************
*    函 数 名: Web 轻量 JSON 解析与生成接口
*    功能说明: web_json.h（零外部依赖、零 malloc 解析树、边界安全，适配 ESP32 esp_http_server）
*    形    参: V1.0
*    返 回 值: JSON token 解析与流式响应构造接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       新建文件（IDF v6.1.1 已移除内置 json 组件，不新增 idf_component.yml 依赖，
*                                      自包含实现递归下降 JSON 解析与流式 JSON 输出）
*********************************************************************************************************
*/
#ifndef __WEB_JSON_H_
#define __WEB_JSON_H_

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WJ_MAX_DEPTH        16      /* 最大 JSON 嵌套深度 */

typedef enum
{
    WJ_UNDEF = 0,
    WJ_OBJ,         /* 对象 */
    WJ_ARR,         /* 数组 */
    WJ_STR,         /* 字符串 */
    WJ_NUM,         /* 数字 */
    WJ_BOOL,        /* 布尔 */
    WJ_NULL         /* null */
} wj_type_t;

/* 节点说明：
 * 1. 对象的 child 指向第一个“键 token”(WJ_STR)，键 token 的 next 指向下一个键 token，键 token 的 child 指向值 token；
 * 2. 数组的 child 指向第一个元素 token，元素 token 的 next 指向下一个元素 token；
 * 3. 字符串 token 的 [start, end) 为原始文本中引号内部（未反转义）的区间。
 */
typedef struct
{
    wj_type_t type;
    int start;
    int end;
    int child;
    int next;
} wj_tok_t;

/* 解析完整 JSON 文本，根 token 固定为 0；成功返回 true，语法错误/超深/超 token 数返回 false */
bool wj_parse(const char *text, size_t len, wj_tok_t *toks, int max_toks);

/* 在对象 token 中按键名查找值 token 索引，不存在返回 -1 */
int wj_obj_get(const char *text, const wj_tok_t *toks, int obj_tok, const char *key);

/* 取数组第 index 个元素 token 索引（0 起始），越界或非数组返回 -1 */
int wj_arr_at(const wj_tok_t *toks, int arr_tok, int index);

/* 统计对象键数或数组元素数，其它类型返回 0 */
int wj_container_count(const wj_tok_t *toks, int tok);

/* 将字符串 token 反转义到 out（含 UTF-8 编码的 \uXXXX），非字符串或容量不足返回 false */
bool wj_to_str(const char *text, const wj_tok_t *toks, int tok, char *out, size_t out_size);

/* 数值/布尔提取（整数拒绝小数与科学计数法截断歧义，非整数范围返回 false） */
bool wj_to_int64(const char *text, const wj_tok_t *toks, int tok, int64_t *out);
bool wj_to_bool(const char *text, const wj_tok_t *toks, int tok, bool *out);

/* 便捷提取：字段不存在或类型不匹配时返回 def */
int64_t wj_get_int(const char *text, const wj_tok_t *toks, int obj_tok, const char *key, int64_t def);
bool    wj_get_bool(const char *text, const wj_tok_t *toks, int obj_tok, const char *key, bool def);

/* ------------------------- 流式 JSON 输出构造器（自动处理逗号、转义与容量边界） ------------------------- */
typedef struct
{
    char *buf;
    size_t cap;         /* 缓冲总容量（含末尾 '\0'） */
    size_t len;         /* 已写入字节数（不含 '\0'） */
    uint8_t depth;      /* 当前嵌套深度 */
    uint16_t used;      /* 各层是否已写过成员的标志位 */
    bool after_key;     /* 刚写完 "key":，下一个写入的是值 */
    bool err;           /* 缓冲区溢出或深度超限时置位 */
} wjw_t;

void wjw_init(wjw_t *w, char *buf, size_t cap);
void wjw_obj_begin(wjw_t *w);
void wjw_obj_end(wjw_t *w);
void wjw_arr_begin(wjw_t *w);
void wjw_arr_end(wjw_t *w);

void wjw_key(wjw_t *w, const char *key);
void wjw_val_str(wjw_t *w, const char *s);
void wjw_val_uint(wjw_t *w, uint64_t v);
void wjw_val_int(wjw_t *w, int64_t v);
void wjw_val_bool(wjw_t *w, bool v);
void wjw_val_float(wjw_t *w, double v, int decimals);

void wjw_kv_str(wjw_t *w, const char *key, const char *val);
void wjw_kv_uint(wjw_t *w, const char *key, uint64_t v);
void wjw_kv_int(wjw_t *w, const char *key, int64_t v);
void wjw_kv_bool(wjw_t *w, const char *key, bool v);
void wjw_kv_float(wjw_t *w, const char *key, double v, int decimals);

/* 结束构造：成功返回字符串长度并保证 '\0' 结尾，溢出返回 -1 */
int wjw_finish(wjw_t *w);

#ifdef __cplusplus
}
#endif

#endif /* __WEB_JSON_H_ */
/******************************************  (END OF FILE) **********************************************/
