/*
*********************************************************************************************************
*    函 数 名: ONVIF Digest 摘要算法接口
*    功能说明: onvif_digest.h
*    形    参: V1.0
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植参考 onvif_digest.h
*        V1.1    2026-12-28   --       CREATED_LENGTH 32→80，满足 GCC 对 %04d 参数最坏输出长度的
*                                     -Werror=format-truncation 分析（实际时间戳仍为 24 字符）
*********************************************************************************************************
*/
#ifndef __ONVIF_DIGEST_H
#define __ONVIF_DIGEST_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NONCE_LENGTH        22
#define NONCE_B64_LENGTH    (((NONCE_LENGTH + 2) / 3) * 4 + 1)
#define CREATED_LENGTH      80
#define PASSWORD_LENGTH     32

int  charIndex(const char *str, char c);
int  base64_encode(unsigned char *sourcedata, char *base64, int len);
int  base64_decode(char *base64, unsigned char *dedata);
void StrToHex(char *pbDest, char *pbSrc);
void stohex(char *buf, char *dst);
int  sha1(const char *input, uint8_t output[20], unsigned size);
int  appendArray(char *arr1, int len1, char *arr2, int len2, char *arr3);
void GetNonce(char *nonce);
void GetCreated(char *datetime);
int  buildBytes(char *nonce, char *created, char *password, char *pwd_dat);
void GetPasswordDigest(char *nonce, char *created, char *password, char *pwd_digest);

#ifdef __cplusplus
}
#endif

#endif
/******************************************  (END OF FILE) **********************************************/
