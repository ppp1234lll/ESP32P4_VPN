/*
*********************************************************************************************************
*    函 数 名: 字节序与数据类型转换接口声明
*    功能说明: convert.h
*    形    参: V1.0
*    返 回 值: 字节序与数据类型转换接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-26   --       字节序与数据类型转换接口声明
*********************************************************************************************************
*/
#ifndef __CONVERT_H__
#define __CONVERT_H__



/* 函数声明 */
uint32_t complement_to_original(uint32_t data);
int8_t hex_to_dec(char c);
uint8_t str_to_hex(uint8_t *buff);
int8_t float_to_str(float value,uint8_t precision,uint8_t *data,uint16_t len);
int base64_encode_http(const uint8_t *input, uint32_t input_len, char *output, uint32_t output_size);

#endif
/******************************************  (END OF FILE) **********************************************/
