/*
*********************************************************************************************************
*    函 数 名: 轻量 JSON 解析/组包接口声明
*    功能说明: mycJSON.h
*    形    参: V1.0
*    返 回 值: 轻量 JSON 解析/组包接口声明
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-26   --       轻量 JSON 解析/组包接口声明
*********************************************************************************************************
*/
#ifndef _MYCJSON_H_
#define _MYCJSON_H_


int8_t my_cjson_create_function(uint8_t *buff, uint8_t mode);
int8_t my_cjson_info_create_function(uint8_t *buff, uint8_t mode);
int8_t my_cjson_data_create_function(uint8_t *buff, uint8_t mode);
int8_t my_cjson_join_string_function(uint8_t *buff,uint8_t *join_t,uint8_t *join_d, uint8_t next);
int8_t my_cjson_join_int_function(uint8_t *buff,uint8_t *join_t,int32_t number, uint8_t next);

#endif
/******************************************  (END OF FILE) **********************************************/
