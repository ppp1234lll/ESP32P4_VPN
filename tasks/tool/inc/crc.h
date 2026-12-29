/*
*********************************************************************************************************
*    函 数 名: CRC16 与累加和校验接口声明
*    功能说明: crc.h
*    形    参: V1.0
*    返 回 值: CRC16 与累加和校验接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-26   --       CRC16 与累加和校验接口声明
*********************************************************************************************************
*/
#ifndef _CRC_H_
#define _CRC_H_

/*
*********************************************************************************************************
*    函 数 名: calc_crc8
*    功能说明: 用于CRC8校验
*    形    参: data 需要校验的首地址  len  数据的长度
*    返 回 值: 
* Note      :  // 按照多项式 X^8+X^2+X^1+1 生成。
*********************************************************************************************************
*/
unsigned char calc_crc8(const unsigned char *data, const unsigned int data_len);

unsigned short usMBCRC16( unsigned char * pucFrame, unsigned short usLen );
unsigned short usSumFunction(unsigned char * pucFrame, unsigned short usLen);

extern unsigned short CRC16_MODBUS(unsigned char *data, unsigned int datalen);

#endif
/******************************************  (END OF FILE) **********************************************/
