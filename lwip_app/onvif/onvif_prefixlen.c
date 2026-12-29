/*
*********************************************************************************************************
*    函 数 名: IPv4 子网掩码前缀转换
*    功能说明: onvif_prefixlen.c（移植自参考工程 onvif_prefixlen.c）
*    形    参: V1.0
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植到 LWIP/onvif：去掉 ./malloc/malloc.h 依赖，修正参考 0xff000000 返回 6 的笔误，
*                                     统一按位计算任意前缀长度（0..32），修正非连续掩码判断
*********************************************************************************************************
*/
#include "onvif_prefixlen.h"
#include <stdio.h>

int ipv4_str2prefixlen(char *ip_str)
{
    unsigned int a = 0, b = 0, c = 0, d = 0;
    if (ip_str == NULL) return -1;
    if (sscanf(ip_str, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return -1;
    if (a > 255U || b > 255U || c > 255U || d > 255U) return -1;
    unsigned int ip_num = (a << 24) | (b << 16) | (c << 8) | d;

    int cnt = 0;
    for (int i = 31; i >= 0; i--) {
        if ((ip_num >> i) & 1U) cnt++;
        else break;
    }
    return cnt;
}

int ipv4_prefixlen2str(int prefixlen, uint8_t *ip_str)
{
    if (ip_str == NULL || prefixlen < 0 || prefixlen > 32) return -1;
    uint32_t mask = (prefixlen == 0) ? 0U : (0xFFFFFFFFU << (32 - prefixlen));
    ip_str[0] = (uint8_t)((mask >> 24) & 0xFFU);
    ip_str[1] = (uint8_t)((mask >> 16) & 0xFFU);
    ip_str[2] = (uint8_t)((mask >> 8) & 0xFFU);
    ip_str[3] = (uint8_t)(mask & 0xFFU);
    return 0;
}

/******************************************  (END OF FILE) **********************************************/
