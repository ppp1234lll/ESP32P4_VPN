/*
*********************************************************************************************************
*    函 数 名: Web 轻量 JSON 解析与生成实现
*    功能说明: web_json.c（递归下降 token 解析 + 流式转义输出，仅依赖 C 标准库）
*    形    参: V1.0
*    返 回 值: JSON 接口实现
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       新建文件：支持对象/数组/字符串(含 \uXXXX 与代理对)/数字/布尔/null，
*                                      最大深度 16，字符串反转义与输出转义完整配对，溢出即报错不截断
*        V1.1    2026-12-28   --       控制字符 u00XX 转义缓冲 esc 6→7（含结尾空字符），修复
*                                      -Werror=format-truncation（原 snprintf 必然截断末位十六进制字符）
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "web_json.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* ------------------------------- 解析器内部状态 ------------------------------- */
typedef struct
{
    const char *s;
    size_t len;
    size_t pos;
    wj_tok_t *toks;
    int max_toks;
    int count;
    int depth;
} wjp_t;

static void wjp_skip_ws(wjp_t *p)
{
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->pos++;
        else break;
    }
}

static int wjp_new_tok(wjp_t *p, wj_type_t type)
{
    if (p->count >= p->max_toks) return -1;
    int idx = p->count++;
    p->toks[idx].type = type;
    p->toks[idx].start = 0;
    p->toks[idx].end = 0;
    p->toks[idx].child = -1;
    p->toks[idx].next = -1;
    return idx;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool read_hex4(const char *s, size_t pos, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_val(s[pos + i]);
        if (h < 0) return false;
        v = (v << 4) | (uint32_t)h;
    }
    *out = v;
    return true;
}

/* 解析字符串 token（含完整转义合法性扫描），成功返回 token 索引 */
static int wjp_parse_str(wjp_t *p)
{
    if (p->pos >= p->len || p->s[p->pos] != '"') return -1;
    size_t content_start = p->pos + 1;
    size_t i = content_start;

    while (i < p->len) {
        unsigned char c = (unsigned char)p->s[i];
        if (c == '"') {
            int tok = wjp_new_tok(p, WJ_STR);
            if (tok < 0) return -1;
            p->toks[tok].start = (int)content_start;
            p->toks[tok].end = (int)i;
            p->pos = i + 1;
            return tok;
        }
        if (c < 0x20) return -1;    /* JSON 禁止裸控制字符 */
        if (c == '\\') {
            i++;
            if (i >= p->len) return -1;
            char esc = p->s[i];
            if (esc == 'u') {
                uint32_t dummy;
                if (i + 4 >= p->len || !read_hex4(p->s, i + 1, &dummy)) return -1;
                i += 5;             /* 'u' + 4 个 hex */
                continue;
            }
            if (esc != '"' && esc != '\\' && esc != '/' && esc != 'b' &&
                esc != 'f' && esc != 'n' && esc != 'r' && esc != 't') {
                return -1;
            }
        }
        i++;
    }
    return -1;
}

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int wjp_parse_val(wjp_t *p);

static int wjp_parse_obj(wjp_t *p)
{
    if (++p->depth > WJ_MAX_DEPTH) return -1;
    int obj = wjp_new_tok(p, WJ_OBJ);
    if (obj < 0) { p->depth--; return -1; }

    p->pos++;   /* '{' */
    int last_key = -1;
    wjp_skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '}') {
        p->pos++;
        p->depth--;
        return obj;
    }

    for (;;) {
        wjp_skip_ws(p);
        int key = wjp_parse_str(p);
        if (key < 0) return -1;

        /* 挂到对象键链尾（只通过键 token 的 next 串联，不碰值 token 的 next） */
        if (last_key < 0) p->toks[obj].child = key;
        else p->toks[last_key].next = key;
        last_key = key;

        wjp_skip_ws(p);
        if (p->pos >= p->len || p->s[p->pos] != ':') return -1;
        p->pos++;

        int val = wjp_parse_val(p);
        if (val < 0) return -1;
        p->toks[key].child = val;

        wjp_skip_ws(p);
        if (p->pos >= p->len) return -1;
        if (p->s[p->pos] == ',') { p->pos++; continue; }
        if (p->s[p->pos] == '}') { p->pos++; p->depth--; return obj; }
        return -1;
    }
}

static int wjp_parse_arr(wjp_t *p)
{
    if (++p->depth > WJ_MAX_DEPTH) return -1;
    int arr = wjp_new_tok(p, WJ_ARR);
    if (arr < 0) { p->depth--; return -1; }

    p->pos++;   /* '[' */
    int last_val = -1;
    wjp_skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == ']') {
        p->pos++;
        p->depth--;
        return arr;
    }

    for (;;) {
        wjp_skip_ws(p);
        int val = wjp_parse_val(p);
        if (val < 0) return -1;
        if (last_val < 0) p->toks[arr].child = val;
        else p->toks[last_val].next = val;
        last_val = val;

        wjp_skip_ws(p);
        if (p->pos >= p->len) return -1;
        if (p->s[p->pos] == ',') { p->pos++; continue; }
        if (p->s[p->pos] == ']') { p->pos++; p->depth--; return arr; }
        return -1;
    }
}

static int wjp_parse_num(wjp_t *p)
{
    size_t start = p->pos;
    size_t i = start;
    if (i < p->len && p->s[i] == '-') i++;
    if (i >= p->len) return -1;
    if (p->s[i] == '0') i++;
    else if (p->s[i] >= '1' && p->s[i] <= '9') {
        while (i < p->len && is_digit(p->s[i])) i++;
    } else {
        return -1;
    }
    if (i < p->len && p->s[i] == '.') {
        i++;
        if (i >= p->len || !is_digit(p->s[i])) return -1;
        while (i < p->len && is_digit(p->s[i])) i++;
    }
    if (i < p->len && (p->s[i] == 'e' || p->s[i] == 'E')) {
        i++;
        if (i < p->len && (p->s[i] == '+' || p->s[i] == '-')) i++;
        if (i >= p->len || !is_digit(p->s[i])) return -1;
        while (i < p->len && is_digit(p->s[i])) i++;
    }

    int tok = wjp_new_tok(p, WJ_NUM);
    if (tok < 0) return -1;
    p->toks[tok].start = (int)start;
    p->toks[tok].end = (int)i;
    p->pos = i;
    return tok;
}

static int wjp_parse_val(wjp_t *p)
{
    wjp_skip_ws(p);
    if (p->pos >= p->len) return -1;
    char c = p->s[p->pos];

    if (c == '{') return wjp_parse_obj(p);
    if (c == '[') return wjp_parse_arr(p);
    if (c == '"') return wjp_parse_str(p);

    int tok = -1;
    if (c == '-' || is_digit(c)) return wjp_parse_num(p);
    if (p->len - p->pos >= 4 && memcmp(p->s + p->pos, "true", 4) == 0) {
        tok = wjp_new_tok(p, WJ_BOOL);
        if (tok < 0) return -1;
        p->toks[tok].start = (int)p->pos;
        p->toks[tok].end = (int)(p->pos + 4);
        p->pos += 4;
        return tok;
    }
    if (p->len - p->pos >= 5 && memcmp(p->s + p->pos, "false", 5) == 0) {
        tok = wjp_new_tok(p, WJ_BOOL);
        if (tok < 0) return -1;
        p->toks[tok].start = (int)p->pos;
        p->toks[tok].end = (int)(p->pos + 5);
        p->pos += 5;
        return tok;
    }
    if (p->len - p->pos >= 4 && memcmp(p->s + p->pos, "null", 4) == 0) {
        tok = wjp_new_tok(p, WJ_NULL);
        if (tok < 0) return -1;
        p->toks[tok].start = (int)p->pos;
        p->toks[tok].end = (int)(p->pos + 4);
        p->pos += 4;
        return tok;
    }
    return -1;
}

bool wj_parse(const char *text, size_t len, wj_tok_t *toks, int max_toks)
{
    if (text == NULL || toks == NULL || max_toks <= 0) return false;
    wjp_t p = { text, len, 0, toks, max_toks, 0, 0 };
    int root = wjp_parse_val(&p);
    if (root != 0) return false;
    wjp_skip_ws(&p);
    return (p.pos == p.len);
}

int wj_obj_get(const char *text, const wj_tok_t *toks, int obj_tok, const char *key)
{
    if (text == NULL || toks == NULL || key == NULL || obj_tok < 0) return -1;
    if (toks[obj_tok].type != WJ_OBJ) return -1;

    size_t key_len = strlen(key);
    for (int k = toks[obj_tok].child; k >= 0; k = toks[k].next) {
        if (toks[k].type != WJ_STR) continue;
        int slen = toks[k].end - toks[k].start;
        /* 键名含反斜杠时退回反转义比较 */
        if (slen == (int)key_len && memcmp(text + toks[k].start, key, key_len) == 0) {
            return toks[k].child;
        }
    }
    /* 兜底处理带 \u 转义的键名 */
    for (int k = toks[obj_tok].child; k >= 0; k = toks[k].next) {
        char buf[64];
        if (wj_to_str(text, toks, k, buf, sizeof(buf)) && strcmp(buf, key) == 0) {
            return toks[k].child;
        }
    }
    return -1;
}

int wj_arr_at(const wj_tok_t *toks, int arr_tok, int index)
{
    if (toks == NULL || arr_tok < 0 || index < 0 || toks[arr_tok].type != WJ_ARR) return -1;
    int v = toks[arr_tok].child;
    for (int i = 0; i < index && v >= 0; i++) v = toks[v].next;
    return v;
}

int wj_container_count(const wj_tok_t *toks, int tok)
{
    if (toks == NULL || tok < 0) return 0;
    if (toks[tok].type != WJ_OBJ && toks[tok].type != WJ_ARR) return 0;
    int n = 0;
    for (int c = toks[tok].child; c >= 0; c = toks[c].next) n++;
    return n;
}

static size_t utf8_encode(uint32_t cp, char *out)
{
    if (cp <= 0x7F) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FF) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp <= 0xFFFF) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

bool wj_to_str(const char *text, const wj_tok_t *toks, int tok, char *out, size_t out_size)
{
    if (text == NULL || toks == NULL || out == NULL || out_size == 0 || tok < 0) return false;
    if (toks[tok].type != WJ_STR) return false;

    int i = toks[tok].start;
    int end = toks[tok].end;
    size_t o = 0;

    while (i < end) {
        char c = text[i];
        if (c != '\\') {
            if (o + 1 >= out_size) return false;
            out[o++] = c;
            i++;
            continue;
        }
        i++;
        if (i >= end) return false;
        char esc = text[i++];
        char one;
        switch (esc) {
            case '"':  one = '"';  break;
            case '\\': one = '\\'; break;
            case '/':  one = '/';  break;
            case 'b':  one = '\b'; break;
            case 'f':  one = '\f'; break;
            case 'n':  one = '\n'; break;
            case 'r':  one = '\r'; break;
            case 't':  one = '\t'; break;
            case 'u': {
                uint32_t cp;
                if (i + 4 > end || !read_hex4(text, (size_t)i, &cp)) return false;
                i += 4;
                /* 代理对合成 */
                if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= end &&
                    text[i] == '\\' && text[i + 1] == 'u') {
                    uint32_t low;
                    if (read_hex4(text, (size_t)(i + 2), &low) && low >= 0xDC00 && low <= 0xDFFF) {
                        cp = 0x10000U + ((cp - 0xD800U) << 10) + (low - 0xDC00U);
                        i += 6;
                    }
                }
                char u8[4];
                size_t un = utf8_encode(cp, u8);
                if (o + un >= out_size) return false;
                memcpy(out + o, u8, un);
                o += un;
                continue;
            }
            default:
                return false;
        }
        if (o + 1 >= out_size) return false;
        out[o++] = one;
    }
    out[o] = '\0';
    return true;
}

bool wj_to_int64(const char *text, const wj_tok_t *toks, int tok, int64_t *out)
{
    if (text == NULL || toks == NULL || out == NULL || tok < 0) return false;
    if (toks[tok].type != WJ_NUM) return false;
    int n = toks[tok].end - toks[tok].start;
    if (n <= 0 || n >= 40) return false;

    char tmp[40];
    memcpy(tmp, text + toks[tok].start, (size_t)n);
    tmp[n] = '\0';
    if (strchr(tmp, '.') != NULL || strchr(tmp, 'e') != NULL || strchr(tmp, 'E') != NULL) return false;

    char *endp = NULL;
    long long v = strtoll(tmp, &endp, 10);
    if (endp == NULL || *endp != '\0') return false;
    *out = (int64_t)v;
    return true;
}

bool wj_to_bool(const char *text, const wj_tok_t *toks, int tok, bool *out)
{
    if (text == NULL || toks == NULL || out == NULL || tok < 0) return false;
    int n = toks[tok].end - toks[tok].start;
    if (toks[tok].type == WJ_BOOL) {
        if (n == 4 && memcmp(text + toks[tok].start, "true", 4) == 0) { *out = true; return true; }
        if (n == 5 && memcmp(text + toks[tok].start, "false", 5) == 0) { *out = false; return true; }
        return false;
    }
    if (toks[tok].type == WJ_NUM && (n == 1) &&
        (text[toks[tok].start] == '0' || text[toks[tok].start] == '1')) {
        *out = (text[toks[tok].start] == '1');
        return true;
    }
    return false;
}

int64_t wj_get_int(const char *text, const wj_tok_t *toks, int obj_tok, const char *key, int64_t def)
{
    int tok = wj_obj_get(text, toks, obj_tok, key);
    int64_t v;
    if (tok >= 0 && wj_to_int64(text, toks, tok, &v)) return v;
    return def;
}

bool wj_get_bool(const char *text, const wj_tok_t *toks, int obj_tok, const char *key, bool def)
{
    int tok = wj_obj_get(text, toks, obj_tok, key);
    bool v;
    if (tok >= 0 && wj_to_bool(text, toks, tok, &v)) return v;
    return def;
}

/* ------------------------------- 流式 JSON 输出构造器 ------------------------------- */
static void wjw_raw(wjw_t *w, const char *s, size_t n)
{
    if (w->err) return;
    if (w->buf == NULL || w->cap == 0 || w->len + n >= w->cap) {
        w->err = true;
        return;
    }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = '\0';
}

static void wjw_putc(wjw_t *w, char c)
{
    wjw_raw(w, &c, 1);
}

static void wjw_escaped(wjw_t *w, const char *s)
{
    wjw_putc(w, '"');
    if (s != NULL) {
        for (const unsigned char *p = (const unsigned char *)s; *p != 0; p++) {
            unsigned char c = *p;
            switch (c) {
                case '"':  wjw_raw(w, "\\\"", 2); break;
                case '\\': wjw_raw(w, "\\\\", 2); break;
                case '\b': wjw_raw(w, "\\b", 2); break;
                case '\f': wjw_raw(w, "\\f", 2); break;
                case '\n': wjw_raw(w, "\\n", 2); break;
                case '\r': wjw_raw(w, "\\r", 2); break;
                case '\t': wjw_raw(w, "\\t", 2); break;
                default:
                    if (c < 0x20) {
                        char esc[7];
                        snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)c);
                        wjw_raw(w, esc, 6);
                    } else {
                        wjw_putc(w, (char)c);
                    }
                    break;
            }
        }
    }
    wjw_putc(w, '"');
}

static void wjw_pre_val(wjw_t *w)
{
    if (w->err) return;
    if (w->after_key) {
        w->after_key = false;
        return;
    }
    if (w->depth > 0) {
        uint16_t mask = (uint16_t)(1u << w->depth);
        if ((w->used & mask) != 0) wjw_putc(w, ',');
        w->used |= mask;
    }
}

void wjw_init(wjw_t *w, char *buf, size_t cap)
{
    if (w == NULL) return;
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->depth = 0;
    w->used = 0;
    w->after_key = false;
    w->err = (buf == NULL || cap < 4);
    if (!w->err) buf[0] = '\0';
}

void wjw_obj_begin(wjw_t *w)
{
    wjw_pre_val(w);
    if (w->depth >= WJ_MAX_DEPTH - 1) { w->err = true; return; }
    wjw_putc(w, '{');
    w->depth++;
    w->used &= (uint16_t)~(1u << w->depth);
}

void wjw_obj_end(wjw_t *w)
{
    if (w->depth == 0 || w->after_key) { w->err = true; return; }
    wjw_putc(w, '}');
    w->depth--;
}

void wjw_arr_begin(wjw_t *w)
{
    wjw_pre_val(w);
    if (w->depth >= WJ_MAX_DEPTH - 1) { w->err = true; return; }
    wjw_putc(w, '[');
    w->depth++;
    w->used &= (uint16_t)~(1u << w->depth);
}

void wjw_arr_end(wjw_t *w)
{
    if (w->depth == 0 || w->after_key) { w->err = true; return; }
    wjw_putc(w, ']');
    w->depth--;
}

void wjw_key(wjw_t *w, const char *key)
{
    if (w->depth == 0 || w->after_key) { w->err = true; return; }
    wjw_pre_val(w);
    wjw_escaped(w, key);
    wjw_putc(w, ':');
    w->after_key = true;
}

void wjw_val_str(wjw_t *w, const char *s)
{
    wjw_pre_val(w);
    if (s == NULL) wjw_raw(w, "null", 4);
    else wjw_escaped(w, s);
}

void wjw_val_uint(wjw_t *w, uint64_t v)
{
    char b[24];
    int n = snprintf(b, sizeof(b), "%llu", (unsigned long long)v);
    if (n < 0) { w->err = true; return; }
    wjw_pre_val(w);
    wjw_raw(w, b, (size_t)n);
}

void wjw_val_int(wjw_t *w, int64_t v)
{
    char b[24];
    int n = snprintf(b, sizeof(b), "%lld", (long long)v);
    if (n < 0) { w->err = true; return; }
    wjw_pre_val(w);
    wjw_raw(w, b, (size_t)n);
}

void wjw_val_bool(wjw_t *w, bool v)
{
    wjw_pre_val(w);
    if (v) wjw_raw(w, "true", 4);
    else wjw_raw(w, "false", 5);
}

void wjw_val_float(wjw_t *w, double v, int decimals)
{
    char b[40];
    if (decimals < 0) decimals = 0;
    if (decimals > 6) decimals = 6;
    int n = snprintf(b, sizeof(b), "%.*f", decimals, v);
    if (n < 0) { w->err = true; return; }
    wjw_pre_val(w);
    wjw_raw(w, b, (size_t)n);
}

void wjw_kv_str(wjw_t *w, const char *key, const char *val)   { wjw_key(w, key); wjw_val_str(w, val); }
void wjw_kv_uint(wjw_t *w, const char *key, uint64_t v)       { wjw_key(w, key); wjw_val_uint(w, v); }
void wjw_kv_int(wjw_t *w, const char *key, int64_t v)         { wjw_key(w, key); wjw_val_int(w, v); }
void wjw_kv_bool(wjw_t *w, const char *key, bool v)           { wjw_key(w, key); wjw_val_bool(w, v); }
void wjw_kv_float(wjw_t *w, const char *key, double v, int d) { wjw_key(w, key); wjw_val_float(w, v, d); }

int wjw_finish(wjw_t *w)
{
    if (w == NULL || w->err || w->depth != 0 || w->after_key) return -1;
    return (int)w->len;
}

/******************************************  (END OF FILE) **********************************************/
