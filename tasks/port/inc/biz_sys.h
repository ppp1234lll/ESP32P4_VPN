/*
*********************************************************************************************************
*    模块名称: 业务层公共基础定义（替代参考 SYSTEM/sys/sys.h）
*    修改记录 :
*        V1.0    2026-12-26   --       系统参数与业务结构兼容定义
*********************************************************************************************************
*/
#ifndef BIZ_SYS_H
#define BIZ_SYS_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

typedef float fp32;
typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t  u8;

union i_c {
    uint32_t i;
    uint8_t  c[4];
};

typedef struct
{
    uint16_t year;
    uint8_t  month;
    uint8_t  data;
    uint8_t  week;
    uint8_t  hour;
    uint8_t  min;
    uint8_t  sec;
} rtc_time_t;

#ifndef RELAY_NUM
#define RELAY_NUM 6
#endif
#ifndef KEYS_COUNT
#define KEYS_COUNT 8
#endif

#define HAL_GetTick()               ((uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS))
#define mymalloc(type, size)        malloc(size)
#define myfree(ptr)                 free(ptr)
#define SRAMIN                      0

static inline void my_mem_set(void *s, uint8_t c, uint32_t n) { memset(s, (int)c, (size_t)n); }
static inline uint8_t Ascii2Hex(uint8_t c)
{
    if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
    if (c >= 'a' && c <= 'f') return (uint8_t)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (uint8_t)(c - 'A' + 10);
    return 0;
}

/* 预处理器在展开前已丢弃未使用的参数，因此无需定义各 DBG_* 常量 */
#define DEBUG_ENABLE(...)           ((void)0)

#endif /* BIZ_SYS_H */
/******************************************  (END OF FILE) **********************************************/
