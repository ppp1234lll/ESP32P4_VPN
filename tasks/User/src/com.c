/*
*********************************************************************************************************
*    函 数 名: 通讯组帧与数据上报
*    功能说明: com.c
*    形    参: V1.19
*    返 回 值: 完成数据组包、收发与解析
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-21   zb/zh    删除 RELAY 上报字段与 GPS 经纬度字段
*        V1.1    2026-11-23   zb/zh    删除 configUSE_DEVIDE_TYPE_DEC 宏相关条件编译分支
*        V1.2    2026-11-23   zb/zh    恢复 ATGM336H 北斗经纬度上报字段 LAT/LNG
*        V1.3    2026-11-23   zb/zh    DS 箱门状态上报增加 configUSE_DOOR 宏控制
*        V1.4    2026-11-23   zb/zh    485透传下发纳入 configUSE_RS485_TRANSPARENT 宏，功能关闭时回错误码而不是静默丢弃
*        V1.5    2026-11-23   zb/zh    支路参数(CHV/CHA/POWER/ELEC)从 configUSE_RELAY 中拆出，改由 configUSE_BRANCH_PARAM 控制
*        V1.6    2026-11-23   zb/zh    上报报文新增 DCV 字段(直流输入电压，单位V，两位小数)，受 configUSE_DC_IN 控制
*        V1.7    2026-11-23   zb/zh    V/A/APOWER/AKW 上报纳入 configUSE_AC220V_VOLT 总开关
*        V1.8    2026-11-23   zb/zh    文件上传命令处理增加 [UPLOAD] 进度打印，定位平台收不到文件问题
*        V1.9    2026-11-23   zb/zh    TID 相关设备号：configUSE_DEVICE_TYPE=1 时统一用 6 位十六进制(%06X)，=0 时保持十进制(%d)；涉及上报帧、各应答 tid 与 CRC 输入
*        V1.10   2026-12-05   zb/zh    TID/设备 ID 的 6 位十六进制统一改为大写(%06X)，同步覆盖应答 tid 与 CRC 输入
*        V1.11   2026-12-26   --       适配 ESP-IDF v6.0 RV32 GCC15.2：修正 uint32_t 打印/scanf 格式与类型转换、
*                                      JSON 键名指针符号；sscanf 端口先读 int 再赋 uint32_t
*        V1.12   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                      app_biz.h/appconfig.h）
*        V1.13   2026-12-31   --       新增平台远程抓拍指令 CONFIGURE_CAMERA_SNAPSHOT(0xB0)：异步触发 UVC 拍照存 SD
*                                      并上传平台，回复受理/忙(0x77)/设备异常(CR_CONFIG_ERROR)
*        V1.14   2026-12-31   --       上报串补入控制板参数（configUSE_CTRL_BOARD=1）并合并控制板 ERR 故障码
*        V1.15   2026-12-31   --       平台上行 JSON 组包由自写 mycJSON 字符串拼接全部改为官方 cJSON 库
*        V1.16   2026-12-31   --       移除 tasks/port 兼容层：GPS 直调 gps_get_data、MAC 直调 ethernet_get_mac、
*                                      对时直调 rtc_set_time、能量格式化/继电器镜像内联为本文件静态逻辑；
*                                      Ascii2Hex/my_mem_set 改标准实现，DEBUG_ENABLE 改 ESP_LOGD；删除 Flash 占位写
*                                      （cJSON_CreateObject/AddStringToObject/AddNumberToObject/PrintUnformatted），
*                                      删除 tasks/cjson 依赖；字段顺序与输出格式（含 ## 帧标记）保持与旧实现一致
*        V1.17   2026-12-31   --       configUSE_CTRL_BOARD=1 时按 T113 iv_report_build_seg 口径组段：从 ctrl_board
*                                      镜像直读 V/A/APOWER/AKW/H/T/P/DS/RELAY/CHV/CHA/POWER/ELEC（紧跟 MN 后），
*                                      字段名恒发取不到留空，不发本地占位与 MIU/WATER；ERR 用合并后码表一次生成
*        V1.18   2026-12-31   --       删除本机传感器采集分支（configUSE_CTRL_BOARD==0 的 det_get_* 调用及
*                                      com_format_energy/str_buff）：本机不接这些传感器，正常上报固定按
*                                      T113 控制板镜像口径组段，ERR 固定用控制板码+本机码合并生成
*        V1.19   2026-12-31   --       0xC4 电源控制改走 app_power_ctrl_function（0xD1）并按结果回 0x01/0x74；
*                                      0xC1 风扇与未实现的 0xDB 回 0x74，不再假回成功或静默丢弃
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#include "main.h"
#include "esp_log.h"
#include "cJSON.h"
#include "com.h"

static const char *TAG = "com";

/*
*********************************************************************************************************
*    函 数 名: com_hex_char_to_u8
*    功能说明: 十六进制字符转数值（'0'-'9'、'a'-'f'、'A'-'F'），非法字符返回 0
*    形    参: @c : 字符
*    返 回 值: 0-15
*********************************************************************************************************
*/
static uint8_t com_hex_char_to_u8(uint8_t c)
{
    if (c >= '0' && c <= '9')
    {
        return (uint8_t)(c - '0');
    }
    if (c >= 'a' && c <= 'f')
    {
        return (uint8_t)(c - 'a' + 10);
    }
    if (c >= 'A' && c <= 'F')
    {
        return (uint8_t)(c - 'A' + 10);
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: com_set_rtc_from_utc
*    功能说明: 平台对时：UTC 秒数转换为北京时间后写入 RTC（bsp_rtc 时区为 CST-8）
*    形    参: @utc_sec : UTC 秒数
*    返 回 值: 无
*********************************************************************************************************
*/
static void com_set_rtc_from_utc(uint32_t utc_sec)
{
    if (utc_sec == 0)
    {
        return;
    }
    time_t t = (time_t)utc_sec + 8 * 3600;
    struct tm tmv;
    if (gmtime_r(&t, &tmv) == NULL)
    {
        return;
    }
    RTC_Time r = {
        .year = tmv.tm_year + 1900,
        .month = tmv.tm_mon + 1,
        .day = tmv.tm_mday,
        .hour = tmv.tm_hour,
        .minute = tmv.tm_min,
        .second = tmv.tm_sec,
        .weekday = tmv.tm_wday,
    };
    rtc_set_time(&r);
}

/*
*********************************************************************************************************
*    函 数 名: com_get_mac_string
*    功能说明: 以 "xx-xx-xx-xx-xx-xx" 格式输出当前以太网 MAC，获取失败输出空串
*    形    参: @buf : 输出缓冲；@buf_size : 缓冲大小
*    返 回 值: 无
*********************************************************************************************************
*/
static void com_get_mac_string(char *buf, size_t buf_size)
{
    if (buf == NULL || buf_size == 0)
    {
        return;
    }
    uint8_t mac[6] = {0};
    if (ethernet_get_mac(mac) != ESP_OK)
    {
        buf[0] = '\0';
        return;
    }
    snprintf(buf, buf_size, "%02x-%02x-%02x-%02x-%02x-%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}


#define COM_HEAD_HEX (0x0F0F)         // 数据头
#define COM_TAIL_HEX (0xFFFF)         // 数据尾

#define COM_REC_HAED_HEX (0xF0F0)     // 接收数据头
#define COM_NUM_VAERSION (0x11)       // 数据版本

/* ECM 链路诊断计数(gsm_ecm.c 的 [ECMSTAT] 汇总打印读取) */
volatile uint32_t g_com_rx_frames   = 0;
volatile uint32_t g_com_rx_qfull    = 0;
volatile uint32_t g_com_rx_oversize = 0;
volatile uint32_t g_com_rx_resync   = 0;
volatile uint32_t g_com_rx_stale    = 0;

static struct com_qn_t sg_comqn_t;    // 请求标识码

static com_parser_t  sg_parser[COM_CH_MAX] = {0};   // 每通道独立组帧状态(静态)
static QueueHandle_t sg_rx_q = NULL;                // 组满帧队列(多生产者/单消费者)

/*
*********************************************************************************************************
*    函 数 名: com_report_get_camera_status
*    功能说明: 获取摄像机工作状态(故障码由 det_set_camera_status 统一设置)
*    形    参: @camera        : 摄像机编号
*    返 回 值: 0-不存在/无IP 1-网络正常 2-网络故障 4-延时 5-丢包
*********************************************************************************************************
*/
uint8_t com_report_get_camera_status(uint8_t camera)
{
    uint8_t ip[4]  = {0};
    uint8_t status = 0;

    if(app_get_camera_function(ip,camera) < 0)
    {
        status = 0;            // 不存在/无IP
    }
    else
    {
        if(eth_get_network_cable_status() == 0)
        {
            status = 2;        // 网线断开 → 网络故障
        }
        else
        {
            status = det_get_camera_status(camera);  // 0-无IP 1-正常 2-故障 4-延时 5-丢包
        }
    }
    return status;
}

/*
*********************************************************************************************************
*    函 数 名: com_report_get_main_network_status
*    功能说明: 获取主网络状态(故障码由 det_set_main_network_status 统一设置)
*    形    参: @main        : 0-主网络1 1-主网络2
*    返 回 值: 0-无IP 1-网络正常 2-网络故障 3-网线断开 4-延时 5-丢包
*********************************************************************************************************
*/
uint8_t com_report_get_main_network_status(uint8_t main)
{
    uint8_t ip[4]  = {0};
    uint8_t status = 0;

    switch(main) 
    {
        case 0:            /* 主网络1 */
            if(eth_get_network_cable_status() == 0) 
            {
                status = 3;                              // 网线断开
            } 
            else 
            {
                app_get_main_network_ping_ip_addr(ip);
                if(ip[0] == 0 && ip[1] == 0 && ip[2] == 0 && ip[3] == 0) 
                    status = 0;                          // 无IP
                else 
                    status = det_get_main_network_status();      // 0-无IP 1-正常 2-故障 4-延时 5-丢包
            }
            break;
        case 1:            /* 主网络2 */
            app_get_main_network_sub_ping_ip_addr(ip); 
            if(ip[0] == 0 && ip[1] == 0 && ip[2] == 0 && ip[3] == 0) 
                status = 0;                              // 无IP
            else 
                status = det_get_main_network_sub_status();      // 0-无IP 1-正常 2-故障 4-延时 5-丢包
            break;
    }
    return status;
}

/*
*********************************************************************************************************
*    函 数 名: com_report_normally_function
*    功能说明: 正常上报
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void com_report_normally_function(uint8_t *data, uint16_t *len, uint8_t cmd)
{
    struct device_param *device = app_get_device_param_function();
    uint16_t        index   = 0;
    uint16_t        size    = 0;
    uint8_t         crc     = 0;
    uint8_t         str[64] ={0};
    uint8_t         *p      = 0;
    
    /* 数据头 */
    data[index++] = '#';
    data[index++] = '#';
    /* 数据长度 */
    data[index++] = '0';
    data[index++] = '0';
    data[index++] = '0';
    data[index++] = '0';
    /* 请求编码QN */
    memset(str,0,sizeof(str));
    
    if(sg_comqn_t.flag == 1) {
        /* 请求上报 */
        sg_comqn_t.flag = 0;
        sprintf((char*)str,"QN=%08u%09u;",(unsigned int)sg_comqn_t.qn1,(unsigned int)sg_comqn_t.qn2);
        strcat((char*)data,(char*)str);
        sg_comqn_t.qn1 = 0;
        sg_comqn_t.qn2 = 0;
    } else {
        /* 主动上报 */
        sprintf((char*)str,"QN=0;");
        strcat((char*)data,(char*)str);
    }
    
    /* 设备唯一标识TID */
#if (configUSE_DEVICE_TYPE == 1)
    memset(str,0,sizeof(str));
    sprintf((char*)str,"TID=%06X;",(unsigned int)device->id.i);
    strcat((char*)data,(char*)str);
#else
    memset(str,0,sizeof(str));
    sprintf((char*)str,"TID=%d;",(unsigned int)device->id.i);
    strcat((char*)data,(char*)str);
#endif
    /* 版本号 */
    memset(str,0,sizeof(str));
    sprintf((char*)str,"VER=%02x;",COM_DATA_VERSION);
    strcat((char*)data,(char*)str);

#if (configUSE_DEVICE_TYPE == 1)
    /** 设备类型 **/
    memset(str,0,sizeof(str));
    sprintf((char*)str,"DEVTYPE=%04X;",DEVICE_TYPE);
    strcat((char*)data,(char*)str);
#endif

    /* 指令参数CP */
    strcat((char*)data,"CP=&&");
    
    /** 系统时间 **/
    memset(str,0,sizeof(str));
    sprintf((char*)str,"DT=%s;",app_get_report_current_time(0));
    strcat((char*)data,(char*)str);

    /** 摄像机的网络状态 **/
    memset(str,0,sizeof(str));
    sprintf((char*)str,"CNS=%01d,%01d,%01d,%01d,%01d,%01d;",
                        com_report_get_camera_status(0),
                        com_report_get_camera_status(1),
                        com_report_get_camera_status(2),
                        com_report_get_camera_status(3),
                        com_report_get_camera_status(4),
                        com_report_get_camera_status(5));
    strcat((char*)data,(char*)str);
    /** 主网网络状态 **/
    memset(str,0,sizeof(str));
    sprintf((char*)str,"MN=%d,%d;", com_report_get_main_network_status(0),
                                    com_report_get_main_network_status(1));
    strcat((char*)data,(char*)str);

    /* T113 口径：电气量/温湿度/姿态/门/继电器/支路参数全部由控制板采集，紧跟 MN 直读控制板镜像 */
    ctrl_board_append_report(data, SEND_MSG_BUF_SIZE - 32U);

    /** 信号强度（本机 4G，T113 位置：紧接 ELEC 之后） **/
    memset(str,0,sizeof(str));
    sprintf((char*)str,"CSQ=%d;",gprs_get_csq_function());
    strcat((char*)data,(char*)str);

    /** 北斗定位信息只包含经纬度即可 */
#if (configUSE_EXT_GPS == 1)
    GPS_Data gnss;
    memset(&gnss, 0, sizeof(gnss));
    gps_get_data(&gnss);
    sprintf((char*)str,"LAT=%.06f;LNG=%.06f;", fabs(gnss.latitude), fabs(gnss.longitude));
    strcat((char*)data,(char*)str);
#endif

    // 错误码（T113 位置：LAT/LNG 之后；控制板码与本机码并集去重后恒发 ERR=N,...;）
    {
        char cb_err_val[600] = {0};
        size_t used = strlen((char*)data);
        size_t left = (size_t)(SEND_MSG_BUF_SIZE - 32U) - used;

        ctrl_board_build_err(cb_err_val, sizeof(cb_err_val));
        if (used < (size_t)(SEND_MSG_BUF_SIZE - 32U))
        {
            snprintf((char*)data + used, left, "ERR=%s;", cb_err_val);
        }
    }

    strcat((char*)data,"&&");
    
    /* 数据长度 */
    size = strlen((char*)data);
    sprintf((char*)str,"%04d",size-6);
    data[2] = str[0];
    data[3] = str[1];
    data[4] = str[2];
    data[5] = str[3];
    /* CRC校验 */
    p = (uint8_t*)strstr((char*)data,"&&");
    if(p == 0) {
        *len = 0;
    } 
    else 
    {
        crc = calc_crc8(p,strlen((char*)p));
        memset(str,0,sizeof(str));
        sprintf((char*)str,"%02x##",crc);
        strcat((char*)data,(char*)str);
        *len = strlen((char*)data);
    }

}

/*
*********************************************************************************************************
*    函 数 名: com_json_add_str
*    功能说明: 向 cJSON 对象添加字符串字段（值为 NULL 时按空串处理，避免库内空指针解引用）
*    形    参: @obj : 目标 cJSON 对象；@key : 字段名；@val : 字段值
*    返 回 值: 无
*********************************************************************************************************
*/
static void com_json_add_str(cJSON *obj, const char *key, const char *val)
{
    if (obj == NULL || key == NULL)
    {
        return;
    }
    (void)cJSON_AddStringToObject(obj, key, (val != NULL) ? val : "");
}

/*
*********************************************************************************************************
*    函 数 名: com_json_output
*    功能说明: 平台报文 cJSON 序列化输出（configUSE_DEVICE_TYPE=1 时前后包 ## 帧标记）并释放对象树
*    形    参: @root : 报文根对象；@pdata : 输出缓冲；@size : 输出长度
*    返 回 值: 无
*********************************************************************************************************
*/
static void com_json_output(cJSON *root, uint8_t *pdata, uint16_t *size)
{
    char *json = (root != NULL) ? cJSON_PrintUnformatted(root) : NULL;

    if (json != NULL)
    {
#if (configUSE_DEVICE_TYPE == 1)
        (void)snprintf((char *)pdata, SEND_MSG_BUF_SIZE, "##%s##", json);
#else
        (void)snprintf((char *)pdata, SEND_MSG_BUF_SIZE, "%s", json);
#endif
        *size = (uint16_t)strlen((char *)pdata);
        cJSON_free(json);
    }
    else
    {
        *size = 0;
    }

    cJSON_Delete(root);
}

/*
*********************************************************************************************************
*    函 数 名: com_query_configuration_function
*    功能说明: 查询配置
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void com_query_configuration_function(uint8_t *pdata, uint16_t *len)
{
    struct device_param     *device     = app_get_device_param_function();
    struct remote_ip        *remote     = app_get_remote_network_function();
    struct local_ip_t       *local      = app_get_local_network_function();
           com_param_t      *comparam   = app_get_com_time_infor();
           carema_t         *ipc        = app_get_carema_param_function();
    struct threshold_params *threshol   = app_get_threshold_param_function();
    struct update_addr    *ota          = app_get_http_ota_function();    
    uint8_t name[16]     = {0};
    char  temp[128]     = {0};
    char  crc_buff[20]  = {0};
    uint8_t crc         = 0;
    uint8_t index       = 0;
    cJSON  *root        = NULL;
    cJSON  *data        = NULL;

    /* 生成校验码 */
#if (configUSE_DEVICE_TYPE == 1)
    sprintf(crc_buff, "%02x%04X%06XE1", COM_DATA_VERSION, DEVICE_TYPE, (unsigned int)device->id.i);
#else
    sprintf(crc_buff, "%02x%dE1", COM_DATA_VERSION, (unsigned int)device->id.i);
#endif
    crc = calc_crc8((uint8_t *)crc_buff, strlen(crc_buff));

    root = cJSON_CreateObject();
    data = cJSON_CreateObject();
    if (root == NULL || data == NULL)
    {
        cJSON_Delete(root);
        cJSON_Delete(data);
        *len = 0;
        return;
    }
    cJSON_AddNumberToObject(root, "code", 0);

    /* 版本号 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%02x",COM_DATA_VERSION);
    com_json_add_str(data, "ver", temp);
#if (configUSE_DEVICE_TYPE == 1)
    /* 设备类型 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%04X",DEVICE_TYPE);
    com_json_add_str(data, "devtype", temp);
#endif

    /* 添加QN */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%08u%09u",(unsigned int)sg_comqn_t.qn1,(unsigned int)sg_comqn_t.qn2);
    com_json_add_str(data, "qn", temp);
    sg_comqn_t.qn1 = 0;
    sg_comqn_t.qn2 = 0;
    sg_comqn_t.flag = 0;
    
    /* ID */
#if (configUSE_DEVICE_TYPE == 1)
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%06X",(unsigned int)device->id.i);
    com_json_add_str(data, "tid", temp);
#else
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",(unsigned int)device->id.i);
    com_json_add_str(data, "tid", temp);
#endif
    /* 通信命令 */
    com_json_add_str(data, "cmd", "E1");

    /* 设备名称 */
    com_json_add_str(data, "tn", (const char *)app_get_device_name());
    /* 终端序列号 */
    memset(temp,0,sizeof(temp));
    start_get_device_id_str((uint8_t *)temp);
    com_json_add_str(data, "tsn", temp);

    /* 内外服务器IP、域名+端口 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%s:%d",remote->inside_iporname,(int)remote->inside_port);
    com_json_add_str(data, "isi", temp);
    /* 外网服务器IP、域名+端口 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%s:%d",remote->outside_iporname,(int)remote->outside_port);
    com_json_add_str(data, "osi", temp);
    
    /* 升级服务器IP、域名+端口 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d.%d.%d.%d:%d",ota->ip[0],ota->ip[1],ota->ip[2],ota->ip[3],(int)ota->port);
    com_json_add_str(data, "usi", temp);

    /* SIM卡序列号 */
    com_json_add_str(data, "iccid", (const char *)gsm_get_sim_ccid_function());
    /* 4G模组IMEI */
    com_json_add_str(data, "imei", (const char *)gprs_get_imei_function());
    /* SIM卡信号强度 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",gprs_get_csq_function());
    com_json_add_str(data, "dbm", temp);
    /* 传输模式 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",app_get_network_mode());
    com_json_add_str(data, "tm", temp);
    /* 网卡MAC地址 */
    com_get_mac_string(temp, sizeof(temp));
    com_json_add_str(data, "mac", temp);
    /* IP */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d.%d.%d.%d",local->ip[0],local->ip[1],local->ip[2],local->ip[3]);
    com_json_add_str(data, "ip", temp);
    /* 子网掩码 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d.%d.%d.%d",local->netmask[0],local->netmask[1],local->netmask[2],local->netmask[3]);
    com_json_add_str(data, "nm", temp);
    /* 网关 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d.%d.%d.%d",local->gateway[0],local->gateway[1],local->gateway[2],local->gateway[3]);
    com_json_add_str(data, "gw", temp);
    /* 主网检测IP */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d.%d.%d.%d,%d.%d.%d.%d", local->ping_ip[0],local->ping_ip[1],local->ping_ip[2],local->ping_ip[3],
                                            local->ping_sub_ip[0],local->ping_sub_ip[1],local->ping_sub_ip[2],local->ping_sub_ip[3]);
    com_json_add_str(data, "mip", temp);
    /* 上报间隔 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d,%d,%d",(int)(comparam->report/1000),0,0);
    com_json_add_str(data, "rt", temp);
    /* ping每轮间隔时间 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",(int)(comparam->ping/1000));
    com_json_add_str(data, "pl", temp);

    /* ping每个设备的间隔时间 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",(int)(comparam->dev_ping/1000));
    com_json_add_str(data, "pn", temp);

    /* 风扇启动、停止温度 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d,%d",threshol->temp_high,threshol->temp_low);
    com_json_add_str(data, "ft", temp);

    /* 风扇启动湿度 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d,%d",threshol->humi_high,threshol->humi_low);
    com_json_add_str(data, "fh", temp);

    /* 网络延时时间设置  20220308*/  
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",threshol->net_delay_time);
    com_json_add_str(data, "pt", temp);

    /* 摄像机IP */
    for(index=0;index<6;index++)
    {
        memset(temp,0,sizeof(temp));
        sprintf(temp,"%d.%d.%d.%d", ipc->ip[index][0],ipc->ip[index][1],\
                                    ipc->ip[index][2],ipc->ip[index][3]);
        sprintf((char*)name,"c%d",index+1);
        com_json_add_str(data, (const char *)name, temp);
    }
#if (configUSE_DEVICE_TYPE == 1)
    /* 过压*/
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",threshol->volt_max);
    com_json_add_str(data, "ov", temp);
    /* 欠压*/
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",threshol->volt_min);
    com_json_add_str(data, "uv", temp);

    /* 过流 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",threshol->current);
    com_json_add_str(data, "oc", temp);

    /* 倾斜角度 */  
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",threshol->angle);
    com_json_add_str(data, "angle", temp);

    /* 漏电 */  
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",threshol->miu);
    com_json_add_str(data, "miu", temp);
#else
    /* 过压、欠压、过流、倾斜度、漏电*/
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d,%d,%d,%d,%d",threshol->volt_max,threshol->volt_min,threshol->current,threshol->angle,threshol->miu);
    com_json_add_str(data, "opovc", temp);
#endif
    /* 重启次数  20220908*/  
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",threshol->net_reload);
    com_json_add_str(data, "lannum", temp);
    
    /* 重启时间  20220908*/  
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",threshol->net_retime);
    com_json_add_str(data, "lantime", temp);
    
    /* 签名校验 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%x",crc);
    com_json_add_str(data, "crc", temp);

    cJSON_AddItemToObject(root, "data", data);
    com_json_output(root, pdata, len);
}
    
/*
*********************************************************************************************************
*    函 数 名: com_heart_pack_function
*    功能说明: 心跳包
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void com_heart_pack_function(uint8_t *data, uint16_t *len)
{
    struct device_param *device = app_get_device_param_function();
    uint8_t             index   = 0;
    uint16_t            crc     = 0;
    
    /* 数据头 */
    data[index++] = (COM_HEAD_HEX&0xff00)>>8; 
    data[index++] = COM_HEAD_HEX&0xff;
    /* 数据版本 */
    data[index++] = COM_DATA_VERSION;

#if (configUSE_DEVICE_TYPE == 1)
    // 设备类型
    data[index++] = (DEVICE_TYPE>>8)&0xff;
    data[index++] = DEVICE_TYPE&0xff;
#endif

    /* 设备ID */
    data[index++] = (device->id.i>>16)&0xff;
    data[index++] = (device->id.i>>8)&0xff;
    data[index++] = (device->id.i>>0)&0xff;
    /* 命令 */
    data[index++] = COM_HEART_UPDATA;
    
    /* 请求标识码 */
    data[index++] = 0;
    data[index++] = 0;
    data[index++] = 0;
    data[index++] = 0;
    
    data[index++] = 0;
    data[index++] = 0;
    data[index++] = 0;
    data[index++] = 0;
    
    /* 数据长度 */
    data[index++] = 0x01;

    /* 数据内容 */
    data[index++] = 0x01;

    /* crc校验 */
    crc = calc_crc8(&data[2],index-2);
    data[index++] = crc;
    
    /* 数据尾 */
    data[index++] = (COM_TAIL_HEX>>8)&0xff;
    data[index++] = (COM_TAIL_HEX)&0xff;
    
    *len = index;
}

/*
*********************************************************************************************************
*    函 数 名: com_ack_function
*    功能说明: 回复数据
*    形    参: ack无
*    返 回 值: 无
*********************************************************************************************************
*/
void com_ack_function(uint8_t *data, uint16_t *len, uint8_t ack, uint8_t error)
{
    struct device_param *device = app_get_device_param_function();
    uint8_t             index   = 0;
    uint16_t            crc     = 0;
    
    /* 数据头 */
    data[index++] = (COM_HEAD_HEX&0xff00)>>8; 
    data[index++] = COM_HEAD_HEX&0xff;
    /* 数据版本 */
    data[index++] = COM_DATA_VERSION;

#if (configUSE_DEVICE_TYPE == 1)
    // 设备类型
    data[index++] = (DEVICE_TYPE>>8)&0xff;
    data[index++] = DEVICE_TYPE&0xff;
#endif

    /* 设备ID */
    data[index++] = (device->id.i>>16)&0xff;
    data[index++] = (device->id.i>>8)&0xff;
    data[index++] = (device->id.i>>0)&0xff;
    /* 命令 */
    data[index++] = ack;
    /* 请求标识码QN */
    if(sg_comqn_t.flag == 1) {
        sg_comqn_t.flag = 0;
    }
    data[index++] = (sg_comqn_t.qn1>>24) & 0xff;
    data[index++] = (sg_comqn_t.qn1>>16) & 0xff;
    data[index++] = (sg_comqn_t.qn1>>8) & 0xff;
    data[index++] = (sg_comqn_t.qn1>>0) & 0xff;
    data[index++] = (sg_comqn_t.qn2>>24) & 0xff;
    data[index++] = (sg_comqn_t.qn2>>16) & 0xff;
    data[index++] = (sg_comqn_t.qn2>>8) & 0xff;
    data[index++] = (sg_comqn_t.qn2>>0) & 0xff;
    
    sg_comqn_t.qn1 = 0;
    sg_comqn_t.qn2 = 0;
    
    /* 数据长度 */
    data[index++] = 0x01;
    
    /* 错误码 */
    data[index++] = error;
    
    /* crc校验 */
    crc = calc_crc8(&data[2],index-2);
    data[index++] = crc;
    
    /* 数据尾 */
    data[index++] = (COM_TAIL_HEX>>8)&0xff;
    data[index++] = (COM_TAIL_HEX)&0xff;
    
    *len = index;
}

/*
*********************************************************************************************************
*    函 数 名: com_version_information
*    功能说明: 上传软件、硬件版本号
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void com_version_information(uint8_t *pdata, uint16_t *size)
{
    struct device_param *device = app_get_device_param_function();
    char  temp[128]     = {0};
    char  crc_buff[50]  = {0};
    uint8_t crc         = 0;
    cJSON  *root        = NULL;
    cJSON  *data        = NULL;

    /* 获取crc校验结果 */
#if (configUSE_DEVICE_TYPE == 1)
    sprintf(crc_buff, "%02x%04X%06XE3", COM_DATA_VERSION, DEVICE_TYPE, (unsigned int)device->id.i);
#else
    sprintf(crc_buff, "%02x%dE3", COM_DATA_VERSION, (unsigned int)device->id.i);
#endif
    crc = calc_crc8((uint8_t *)crc_buff, strlen(crc_buff));
    
    root = cJSON_CreateObject();
    data = cJSON_CreateObject();
    if (root == NULL || data == NULL)
    {
        cJSON_Delete(root);
        cJSON_Delete(data);
        *size = 0;
        return;
    }
    cJSON_AddNumberToObject(root, "code", 0);
    
    /* 添加QN */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%08u%09u",(unsigned int)sg_comqn_t.qn1,(unsigned int)sg_comqn_t.qn2);
    com_json_add_str(root, "qn", temp);
    sg_comqn_t.qn1 = 0;
    sg_comqn_t.qn2 = 0;
    sg_comqn_t.flag = 0;
    
    /* 版本号 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%02x",COM_DATA_VERSION);
    com_json_add_str(data, "ver", temp);

#if (configUSE_DEVICE_TYPE == 1)
    /* 设备类型 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%04X",DEVICE_TYPE);
    com_json_add_str(data, "devtype", temp);
#endif

    /* ID */
#if (configUSE_DEVICE_TYPE == 1)
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%06X",(unsigned int)device->id.i);
    com_json_add_str(data, "tid", temp);
#else
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",(unsigned int)device->id.i);
    com_json_add_str(data, "tid", temp);
#endif

    /* 通信命令 */
    com_json_add_str(data, "cmd", "E3");

    com_json_add_str(data, "mod", (const char *)HARD_NO_STR);
    com_json_add_str(data, "sysver", (const char *)SOFT_NO_STR);    

    /* 终端序列号 */
    memset(temp,0,sizeof(temp));
    start_get_device_id_str((uint8_t*)temp);
    com_json_add_str(data, "tsn", temp);

    /* 签名校验 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%x",crc);
    com_json_add_str(data, "crc", temp);

    cJSON_AddItemToObject(root, "data", data);
    com_json_output(root, pdata, size);
}

/*
*********************************************************************************************************
*    函 数 名: com_ipc_device_information
*    功能说明: 上传摄像机设备信息
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int com_ipc_device_information(uint8_t *pdata, uint16_t *size)
{
    struct device_param     *device   = app_get_device_param_function();
    IPC_Info_t *ipc_data = onvif_get_ipc_param();

    uint8_t name[16]     = {0};
    char  temp[128]     = {0};
    char  crc_buff[20]    = {0};
    uint8_t crc            = 0;
    cJSON  *root           = NULL;
    cJSON  *data           = NULL;

    /* 生成校验码 */
#if (configUSE_DEVICE_TYPE == 1)
    sprintf(crc_buff, "%02x%04X%06XE4", COM_DATA_VERSION, DEVICE_TYPE, (unsigned int)device->id.i);
#else
    sprintf(crc_buff, "%02x%dE4", COM_DATA_VERSION, (unsigned int)device->id.i);
#endif
    crc = calc_crc8((uint8_t *)crc_buff, strlen(crc_buff));
    
    root = cJSON_CreateObject();
    data = cJSON_CreateObject();
    if (root == NULL || data == NULL)
    {
        cJSON_Delete(root);
        cJSON_Delete(data);
        *size = 0;
        return -1;
    }
    cJSON_AddNumberToObject(root, "code", 0);
    
    /* 添加QN */ 
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%08u%09u",(unsigned int)sg_comqn_t.qn1,(unsigned int)sg_comqn_t.qn2);
    com_json_add_str(root, "qn", temp);
    sg_comqn_t.qn1 = 0;
    sg_comqn_t.qn2 = 0;
    sg_comqn_t.flag = 0;
    
    /* 版本号 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%02x",COM_DATA_VERSION);
    com_json_add_str(data, "ver", temp);
#if (configUSE_DEVICE_TYPE == 1)
    /* 设备类型 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%04X",DEVICE_TYPE);
    com_json_add_str(data, "devtype", temp);
#endif
    
    /* ID */
#if (configUSE_DEVICE_TYPE == 1)
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%06X",(unsigned int)device->id.i);
    com_json_add_str(data, "tid", temp);
#else
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",(unsigned int)device->id.i);
    com_json_add_str(data, "tid", temp);
#endif
    /* 通信命令 */
    com_json_add_str(data, "cmd", "E4");

    // 摄像机数量
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",ipc_data->ipc_num);
    com_json_add_str(data, "num", temp);

    for(uint8_t i = 0;i<ipc_data->ipc_num && i < 10U;i++)
    {
        memset(temp,0,sizeof(temp));
        memset(name,0,sizeof(name));
        sprintf(temp,"%d.%d.%d.%d", ipc_data->ipc_param[i].ip[0],ipc_data->ipc_param[i].ip[1],\
                                    ipc_data->ipc_param[i].ip[2],ipc_data->ipc_param[i].ip[3]);
        sprintf((char*)name,"ip%d",i);    
        com_json_add_str(data, (const char *)name, temp);

        memset(temp,0,sizeof(temp));
        memset(name,0,sizeof(name));
        sprintf(temp,"%02x:%02x:%02x:%02x:%02x:%02x", 
                        ipc_data->ipc_param[i].mac[0],ipc_data->ipc_param[i].mac[1],\
                        ipc_data->ipc_param[i].mac[2],ipc_data->ipc_param[i].mac[3],\
                        ipc_data->ipc_param[i].mac[4],ipc_data->ipc_param[i].mac[5]);
        sprintf((char*)name,"mac%d",i);
        com_json_add_str(data, (const char *)name, temp);

        memset(name,0,sizeof(name));
        sprintf((char*)name,"bd%d",i);
        cJSON_AddNumberToObject(data, (const char *)name, ipc_data->ipc_param[i].brand);
        
        memset(temp,0,sizeof(temp));
        memset(name,0,sizeof(name));
        sprintf(temp,"%s",ipc_data->ipc_param[i].model);
        sprintf((char*)name,"mod%d",i);
        com_json_add_str(data, (const char *)name, temp);
        
        memset(temp,0,sizeof(temp));
        memset(name,0,sizeof(name));
        sprintf(temp,"%s",ipc_data->ipc_param[i].osd);
        sprintf((char*)name,"osd%d",i);
        com_json_add_str(data, (const char *)name, temp);
        
    }

    /* 签名校验 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%x",crc);
    com_json_add_str(data, "crc", temp);

    cJSON_AddItemToObject(root, "data", data);
    com_json_output(root, pdata, size);
    return 0;
} 

/*
*********************************************************************************************************
*    函 数 名: com_device_snmp_information
*    功能说明: 上传SNMP设备信息
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int com_device_snmp_information(uint8_t *pdata, uint16_t *size)
{
    struct device_param     *device   = app_get_device_param_function();
    snmp_param_t *snmp_param = snmp_get_snmp_param();
    uint8_t snmp_dev_type = app_get_snmp_dev_type_function();//设备类型:0-5摄像机  6:光猫  7:交换机
    uint8_t snmp_ipc_brand = snmp_get_snmp_ipc_brand();
        
    char  temp[128]     = {0};
    char  crc_buff[20]    = {0};
    uint8_t crc            = 0;
    cJSON  *root           = NULL;
    cJSON  *data           = NULL;

    /* 生成校验码 */
#if (configUSE_DEVICE_TYPE == 1)
    sprintf(crc_buff, "%02x%04X%06XE7", COM_DATA_VERSION, DEVICE_TYPE, (unsigned int)device->id.i);
#else
    sprintf(crc_buff, "%02x%dE7", COM_DATA_VERSION, (unsigned int)device->id.i);
#endif
    crc = calc_crc8((uint8_t *)crc_buff, strlen(crc_buff));
    
    root = cJSON_CreateObject();
    data = cJSON_CreateObject();
    if (root == NULL || data == NULL)
    {
        cJSON_Delete(root);
        cJSON_Delete(data);
        *size = 0;
        return -1;
    }
    cJSON_AddNumberToObject(root, "code", 0);
    
    /* 添加QN */ 
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%08u%09u",(unsigned int)sg_comqn_t.qn1,(unsigned int)sg_comqn_t.qn2);
    com_json_add_str(root, "qn", temp);
    sg_comqn_t.qn1 = 0;
    sg_comqn_t.qn2 = 0;
    sg_comqn_t.flag = 0;
    
    /* 版本号 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%02x",COM_DATA_VERSION);
    com_json_add_str(data, "ver", temp);
#if (configUSE_DEVICE_TYPE == 1)
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%04X",DEVICE_TYPE);
    com_json_add_str(data, "devtype", temp);
#endif    
    /* ID */
#if (configUSE_DEVICE_TYPE == 1)
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%06X",(unsigned int)device->id.i);
    com_json_add_str(data, "tid", temp);
#else
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",(unsigned int)device->id.i);
    com_json_add_str(data, "tid", temp);
#endif
    /* 通信命令 */
    com_json_add_str(data, "cmd", "E7");

    // SNMP设备类型
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",snmp_dev_type+1);
    com_json_add_str(data, "num", temp);

    switch(snmp_dev_type)
    {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
            // SNMP设备品牌
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->ipc_param[snmp_ipc_brand][IPC_BRAND]);
            com_json_add_str(data, "brand", temp);
            // 型号
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->ipc_param[snmp_ipc_brand][IPC_MODEL]);
            com_json_add_str(data, "model", temp);
            // 序列号
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->ipc_param[snmp_ipc_brand][IPC_SERIAL]);
            com_json_add_str(data, "sid", temp);
            // CPU使用率
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->ipc_param[snmp_ipc_brand][IPC_CPU]);
            com_json_add_str(data, "cpu", temp);
            // 内存使用率
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->ipc_param[snmp_ipc_brand][IPC_MEM]);
            com_json_add_str(data, "mem", temp);
            // 实时码流
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->ipc_param[snmp_ipc_brand][IPC_RATE]);
            com_json_add_str(data, "rate", temp);
            // mac
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->ipc_param[snmp_ipc_brand][IPC_MAC]);
            com_json_add_str(data, "mac", temp);
            break;
        case 6:
            // SNMP设备品牌
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->onv_param[snmp_ipc_brand][ONV_BRAND]);
            com_json_add_str(data, "brand", temp);
            // 型号
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->onv_param[snmp_ipc_brand][ONV_MODEL]);
            com_json_add_str(data, "model", temp);
            // 光功率
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->onv_param[snmp_ipc_brand][ONV_POWER]);
            com_json_add_str(data, "lpower", temp);
            // 端口状态
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->onv_param[snmp_ipc_brand][ONV_PORT]);
            com_json_add_str(data, "port", temp);
        break;
        case 7:
            // SNMP设备品牌
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->switch_param[0].brand);
            com_json_add_str(data, "brand", temp);
            // 型号
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%s", snmp_param->switch_param[0].device_model);
            com_json_add_str(data, "model", temp);
            // 端口状态
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", \
                snmp_param->switch_param[0].port_status[0], \
                snmp_param->switch_param[0].port_status[1], \
                snmp_param->switch_param[0].port_status[2], \
                snmp_param->switch_param[0].port_status[3], \
                snmp_param->switch_param[0].port_status[4], \
                snmp_param->switch_param[0].port_status[5], \
                snmp_param->switch_param[0].port_status[6], \
                snmp_param->switch_param[0].port_status[7], \
                snmp_param->switch_param[0].port_status[8], \
                snmp_param->switch_param[0].port_status[9]);
            com_json_add_str(data, "port", temp);
            // POE端口状态
            memset(temp,0,sizeof(temp));
            sprintf(temp,"%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", \
                snmp_param->switch_param[0].port_poe[0], \
                snmp_param->switch_param[0].port_poe[1], \
                snmp_param->switch_param[0].port_poe[2], \
                snmp_param->switch_param[0].port_poe[3], \
                snmp_param->switch_param[0].port_poe[4], \
                snmp_param->switch_param[0].port_poe[5], \
                snmp_param->switch_param[0].port_poe[6], \
                snmp_param->switch_param[0].port_poe[7], \
                snmp_param->switch_param[0].port_poe[8], \
                snmp_param->switch_param[0].port_poe[9]);
            com_json_add_str(data, "poe", temp);
        break;
    }
    /* 签名校验 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%x",crc);
    com_json_add_str(data, "crc", temp);

    cJSON_AddItemToObject(root, "data", data);
    com_json_output(root, pdata, size);
    return 0;
} 

/*
*********************************************************************************************************
*    函 数 名: com_device_ping_information
*    功能说明: 上传ping信息
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int com_device_ping_information(uint8_t *pdata, uint16_t *size)
{
    struct device_param     *device   = app_get_device_param_function();
    eth_ping_t *ping_info = eth_get_ping_info();
        
    char  temp[128]     = {0};
    char  crc_buff[20]  = {0};
    uint8_t crc         = 0;
    uint8_t index       = 0;
    uint8_t name[16]     = {0};
    uint16_t ping_time  = 0;
    cJSON  *root        = NULL;
    cJSON  *data        = NULL;

    /* 生成校验码 */
#if (configUSE_DEVICE_TYPE == 1)
    sprintf(crc_buff, "%02x%04X%06XE8", COM_DATA_VERSION, DEVICE_TYPE, (unsigned int)device->id.i);
#else
    sprintf(crc_buff, "%02x%dE8", COM_DATA_VERSION, (unsigned int)device->id.i);
#endif
    crc = calc_crc8((uint8_t *)crc_buff, strlen(crc_buff));
    
    root = cJSON_CreateObject();
    data = cJSON_CreateObject();
    if (root == NULL || data == NULL)
    {
        cJSON_Delete(root);
        cJSON_Delete(data);
        *size = 0;
        return -1;
    }
    cJSON_AddNumberToObject(root, "code", 0);
    
    /* 添加QN */ 
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%08u%09u",(unsigned int)sg_comqn_t.qn1,(unsigned int)sg_comqn_t.qn2);
    com_json_add_str(root, "qn", temp);
    sg_comqn_t.qn1 = 0;
    sg_comqn_t.qn2 = 0;
    sg_comqn_t.flag = 0;

    /* 版本号 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%02x",COM_DATA_VERSION);
    com_json_add_str(data, "ver", temp);
#if (configUSE_DEVICE_TYPE == 1)
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%04X",DEVICE_TYPE);
    com_json_add_str(data, "devtype", temp);
#endif    

    /* ID */
#if (configUSE_DEVICE_TYPE == 1)
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%06X",(unsigned int)device->id.i);
    com_json_add_str(data, "tid", temp);
#else
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%d",(unsigned int)device->id.i);
    com_json_add_str(data, "tid", temp);
#endif
    /* 通信命令 */
    com_json_add_str(data, "cmd", "E8");

    /* ping信息: st1/dt1 ~ st4/dt4 */
    if (ping_info != NULL)
    {
        for (index = 0; index < 4; index++)
        {
            memset(name, 0, sizeof(name));
            sprintf((char *)name, "st%d", index + 1);
            cJSON_AddNumberToObject(data, (const char *)name, (int)ping_info->status[index]);

            ping_time = (ping_info->status[index] != 0U) ? ping_info->times[index] : 0U;
            memset(name, 0, sizeof(name));
            sprintf((char *)name, "dt%d", index + 1);
            cJSON_AddNumberToObject(data, (const char *)name, (int)ping_time);
        }
    }

    /* 签名校验 */
    memset(temp,0,sizeof(temp));
    sprintf(temp,"%x",crc);
    com_json_add_str(data, "crc", temp);

    cJSON_AddItemToObject(root, "data", data);
    com_json_output(root, pdata, size);
    return 0;
} 
	
/*
*********************************************************************************************************
*    函 数 名: com_rs485_up_param_function
*    功能说明: RS485上行数据
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_rs485_up_param_function(uint8_t *rs485data, uint8_t *data, uint16_t *len)
{
	struct device_param *device = app_get_device_param_function();
	uint8_t 			index   = 0;
	uint16_t			crc     = 0;
	
	/* 帧头 */
	data[index++] = (COM_HEAD_HEX&0xff00)>>8; 
	data[index++] =  COM_HEAD_HEX&0xff;
	/* 数据版本 */
	data[index++] = COM_NUM_VAERSION;

#if (configUSE_DEVICE_TYPE == 1)
    // 设备类型
    data[index++] = (DEVICE_TYPE>>8)&0xff;
    data[index++] = DEVICE_TYPE&0xff;
#endif

	/* 设备ID */
	data[index++] = (device->id.i>>16)&0xff;
	data[index++] = (device->id.i>>8)&0xff;
	data[index++] = (device->id.i>>0)&0xff;
	/* 命令 */
	data[index++] = CONFIGURE_RS485_UOSTREAM;
	
	/* 标识 */
	data[index++] = 0;
	data[index++] = 0;
	data[index++] = 0;
	data[index++] = 0;
	
	data[index++] = 0;
	data[index++] = 0;
	data[index++] = 0;
	data[index++] = 0;
	
	/* 数据长度 */
	data[index++] = rs485data[0];

	/* 数据 */
	for(uint8_t i=0;i < rs485data[0];i++)
		data[index++] = rs485data[i+1];

	/* crc校验 */
	crc = calc_crc8(&data[2],index-2);
	data[index++] = crc;
	
	/* 帧尾 */
	data[index++] = (COM_TAIL_HEX>>8)&0xff;
	data[index++] = (COM_TAIL_HEX)&0xff;
	
	*len = index;
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_configure_server_domain_name
*    功能说明: 处理配置服务器域名函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t com_deal_configure_server_domain_name(com_rec_data_t *buff)
{
    struct remote_ip *remote     = app_get_remote_network_function();
    struct update_addr *ota_p    = app_get_http_ota_function();
    int temp[4] = {0};
    int port[1] = {0};
    int8_t ret = 0;
    char *p1 = NULL;
    char *p2 = NULL;
    uint8_t mode  = 0;
    
    p1 = strstr((char*)buff->buff,"outer##");
    if (p1 != NULL) {
        memset(remote->outside_iporname,0,sizeof(remote->outside_iporname));
        p1 += 7;
        if (sscanf((char*)p1, "%63[^:]:%d", (char *)remote->outside_iporname, &port[0]) == 2) { remote->outside_port = (uint32_t)port[0]; }
        mode = 1;
        goto EXIT;
    }
        
    p1 = strstr((char*)buff->buff,"all##");
    if (p1 != NULL) 
    {
        p1 += 5;
        p2 = p1;
        p1 = strchr((char*)p1,',');
        if( p1 != NULL ) 
        {
            p1[0] = 0;
            p1     += 1;
            
            app_save_backups_remote_param_function();  // 备份服务器信息
            memset(remote->inside_iporname,0,sizeof(remote->inside_iporname));
            memset(remote->outside_iporname,0,sizeof(remote->outside_iporname));
            if (sscanf((char*)p2, "%63[^:]:%d", (char *)remote->inside_iporname, &port[0]) == 2) { remote->inside_port = (uint32_t)port[0]; }
            if (sscanf((char*)p1, "%63[^:]:%d", (char *)remote->outside_iporname, &port[0]) == 2) { remote->outside_port = (uint32_t)port[0]; }
        }
        mode = 1;
        goto EXIT;
    }
    
    p1 = strstr((char*)buff->buff,"update##");
    if (p1 != NULL) {
        memset(ota_p->ip,0,sizeof(ota_p->ip));
        p1 += 8;
        ret = sscanf(p1,"%d.%d.%d.%d:%d",&temp[0],&temp[1],&temp[2],&temp[3],&port[0]);
        ota_p->ip[0] = temp[0];
        ota_p->ip[1] = temp[1];
        ota_p->ip[2] = temp[2];
        ota_p->ip[3] = temp[3];
        ota_p->port  = port[0];
//        sscanf((char*)p1,"%63[^:]:%d",ota_p->update_url,&ota_p->update_port);
        mode = 3;
        goto EXIT;
    }
    
    if ( p1 == NULL ) {
        /* 设置回传 */
        app_set_reply_parameters_function(buff->cmd,0x74);
        return ret;
    }
    EXIT:
    /* 设置回传 */
    app_set_send_result_function(SR_OK);
    app_set_reply_parameters_function(buff->cmd,0x01);
    vTaskDelay(100);              // 延时10ms
    
    switch(mode)
    {
        case 1:app_set_save_infor_function(SAVE_FLAG_REMOTE_NETWORK); break;
        case 3:app_set_http_ota_function(*ota_p);  break;
        default:  break;
    }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_configure_server_mode
*    功能说明: 设置服务器模式
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_configure_server_mode(com_rec_data_t *buff)
{
    struct local_ip_t *local = app_get_local_network_function();

    local->server_mode = buff->buff[0];
    app_set_send_result_function(SR_OK);
    app_set_reply_parameters_function(buff->cmd,0x01);
    vTaskDelay(100);              // 延时10ms
    app_set_save_infor_function(SAVE_FLAG_LOCAL_NETWORK);
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_update_system_function
*    功能说明: 处理更新
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_update_system_function(com_rec_data_t *buff)
{
    ESP_LOGD(TAG,"[OTA] cmd received, upload=%d update=%d\r\n",
                 upload_get_mode_function(), update_get_mode_function());

    /* 更新与上传互斥，任一进行中则拒绝 */
    if((update_get_mode_function() != UPDATE_MODE_NULL) || (upload_get_mode_function() != UPLOAD_MODE_NULL))
    {
        ESP_LOGD(TAG,"[OTA] busy, reject 0x77\r\n");
        app_set_reply_parameters_function(buff->cmd,0x77);  // 错误，正在更新或上传
        vTaskDelay(1000);  
    }
    else
    {
        app_set_reply_parameters_function(buff->cmd,0x02);
        vTaskDelay(1000);  
        
#if (configUSE_ECM_COMM == 1)
        /* ECM 模式下 4G 是 USB 网卡, OTA 必须走 lwIP, 不再走 AT/GPRS 指令通道 */
        if(gsm_get_network_connect_status_function() != 0)
        {
            ESP_LOGD(TAG,"[OTA] set mode LWIP(ECM)\r\n");
            update_set_update_mode(UPDATE_MODE_LWIP);
        }
        else
            ESP_LOGD(TAG,"gsm is not connect!!!\n");
#else
        if(gsm_get_network_connect_status_function() != 0)
        {
            ESP_LOGD(TAG,"[OTA] set mode GPRS\r\n");
            update_set_update_mode(UPDATE_MODE_GPRS);
        }
        else
            ESP_LOGD(TAG,"gsm is not connect!!!\n");
#endif

        if(eth_get_tcp_status() == 2)
        {
            ESP_LOGD(TAG,"[OTA] set mode LWIP(ETH)\r\n");
            update_set_update_mode(UPDATE_MODE_LWIP);
        }
        else
            ESP_LOGD(TAG,"eth is not connect!!!\n");
    }
}

/*
*********************************************************************************************************
*    函 数 名: com_set_now_time_function
*    功能说明: 设置当前时间
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_set_now_time_function(com_rec_data_t *buff)
{
    uint32_t time = buff->buff[0];
    
    time = (time<<8)|buff->buff[1];
    time = (time<<8)|buff->buff[2];
    time = (time<<8)|buff->buff[3];
    
    com_set_rtc_from_utc(time);
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_configure_server_ip_port
*    功能说明: 处理配置服务器IP端口
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_configure_server_ip_port(com_rec_data_t *buff)
{
    struct remote_ip *remote = app_get_remote_network_function();
    uint16_t temp = 0;
    
    memset(remote->inside_iporname,0,sizeof(remote->inside_iporname));
    sprintf((char*)remote->inside_iporname,"%d.%d.%d.%d",buff->buff[0],\
                                                         buff->buff[1],\
                                                         buff->buff[2],\
                                                         buff->buff[3]);
    temp = buff->buff[4];
    remote->inside_port = (temp<<8)|buff->buff[5];
    
    app_set_save_infor_function(SAVE_FLAG_REMOTE_NETWORK);
    app_set_reply_parameters_function(buff->cmd,0x01);
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_configure_local_network
*    功能说明: 配置设备IP、子网掩码、网关
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_configure_local_network(com_rec_data_t *buff)
{
    struct local_ip_t *local = app_get_local_network_function();
    
    local->ip[0] = buff->buff[0];
    local->ip[1] = buff->buff[1];
    local->ip[2] = buff->buff[2];
    local->ip[3] = buff->buff[3];
    
    local->netmask[0] = buff->buff[4];
    local->netmask[1] = buff->buff[5];
    local->netmask[2] = buff->buff[6];
    local->netmask[3] = buff->buff[7];
    
    local->gateway[0] = buff->buff[8];
    local->gateway[1] = buff->buff[9];
    local->gateway[2] = buff->buff[10];
    local->gateway[3] = buff->buff[11];

    /* 设置回传 */
    app_set_send_result_function(SR_OK);
    app_set_reply_parameters_function(buff->cmd,0x01);
    vTaskDelay(100);              // 延时10ms
    
    /* 保存 */
    app_set_save_infor_function(SAVE_FLAG_LOCAL_NETWORK);
    eth_set_network_reset();
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_configure_mac
*    功能说明: 配置设备mac
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_configure_mac(com_rec_data_t *buff)
{
    struct local_ip_t *local = app_get_local_network_function();
    
    local->mac[0] = buff->buff[0];
    local->mac[1] = buff->buff[1];
    local->mac[2] = buff->buff[2];
    local->mac[3] = buff->buff[3];
    local->mac[4] = buff->buff[4];
    local->mac[5] = buff->buff[5]; 
    
    /* 设置回传 */
    app_set_send_result_function(SR_OK);
    app_set_reply_parameters_function(buff->cmd,0x01);
    vTaskDelay(100);              // 延时10ms
    
    /* 保存（参数持久化由 save.c 写 NVS 完成） */
    app_set_save_infor_function(SAVE_FLAG_LOCAL_NETWORK);
    eth_set_network_hw_reset();
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_configure_device_id
*    功能说明: 配置设备ID
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
/*
*********************************************************************************************************
*    函 数 名: com_deal_configure_tunnel_param
*    功能说明: 配置隧道转发参数(FC): 数据为 "IP:port,token" ASCII 串, 更新后触发隧道重连
*    形    参: buff 接收数据
*    返 回 值: 无
*********************************************************************************************************
*/
void com_deal_configure_tunnel_param(com_rec_data_t *buff)
{
    tunnel_param_t param;
    uint8_t host[32] = {0};
    uint8_t token[32] = {0};
    uint8_t port_str[8] = {0};
    uint32_t port_val = 0;
    uint8_t i = 0;
    uint8_t idx = 0;
    uint8_t ok = 1;

    memcpy(&param, app_get_tunnel_param_function(), sizeof(param));

    while ((idx < buff->size) && (buff->buff[idx] != ':') && (i < (sizeof(host) - 1)))
    {
        host[i++] = buff->buff[idx++];
    }
    if ((idx >= buff->size) || (buff->buff[idx] != ':') || (i == 0))
    {
        ok = 0;
    }
    else
    {
        idx++;
        i = 0;
        while ((idx < buff->size) && (buff->buff[idx] != ',') && (i < (sizeof(port_str) - 1)))
        {
            port_str[i++] = buff->buff[idx++];
        }
        if ((idx >= buff->size) || (buff->buff[idx] != ',') || (i == 0))
        {
            ok = 0;
        }
        else
        {
            for (uint8_t j = 0; j < i; j++)
            {
                if ((port_str[j] < '0') || (port_str[j] > '9'))
                {
                    ok = 0;
                    break;
                }
                port_val = (port_val * 10) + (port_str[j] - '0');
                if (port_val > 65535)
                {
                    ok = 0;
                    break;
                }
            }
            idx++;
            i = 0;
            while ((idx < buff->size) && (i < (sizeof(token) - 1)))
            {
                token[i++] = buff->buff[idx++];
            }
            if ((i == 0) || (port_val == 0))
            {
                ok = 0;
            }
        }
    }

    if (ok != 0)
    {
        memset(param.host, 0, sizeof(param.host));
        memcpy(param.host, host, strlen((char*)host));
        memset(param.token, 0, sizeof(param.token));
        memcpy(param.token, token, strlen((char*)token));
        param.port = (uint16_t)port_val;
        param.enable = 1;
        app_set_tunnel_param_function(param);
        app_set_send_result_function(SR_OK);
        app_set_reply_parameters_function(buff->cmd, 0x01);
    }
    else
    {
        app_set_send_result_function(SR_ERROR);
        app_set_reply_parameters_function(buff->cmd, CR_CONFIG_ERROR);
    }
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_configure_tunnel_channel
*    功能说明: 配置隧道转发通道(FD): 4 字节通道号, 0=本机WEB, 1~6=摄像机通道
*    形    参: buff 接收数据
*    返 回 值: 无
*********************************************************************************************************
*/
void com_deal_configure_tunnel_channel(com_rec_data_t *buff)
{
    tunnel_param_t param;
    uint32_t channel = 0;
    uint8_t target = 0;
    uint8_t cam_ip[4] = {0};

    if (buff->size != 4)
    {
        app_set_send_result_function(SR_ERROR);
        app_set_reply_parameters_function(buff->cmd, CR_CONFIG_ERROR);
        return;
    }

    channel = ((uint32_t)buff->buff[0] << 24) | ((uint32_t)buff->buff[1] << 16) |
              ((uint32_t)buff->buff[2] << 8) | (uint32_t)buff->buff[3];
    if (channel > 6)
    {
        app_set_send_result_function(SR_ERROR);
        app_set_reply_parameters_function(buff->cmd, CR_CONFIG_ERROR);
        return;
    }

    target = (uint8_t)channel;
    if ((target != 0) && (app_get_camera_function(cam_ip, (uint8_t)(target - 1)) != 0))
    {
        app_set_send_result_function(SR_ERROR);
        app_set_reply_parameters_function(buff->cmd, CR_CONFIG_ERROR);
        return;
    }

    memcpy(&param, app_get_tunnel_param_function(), sizeof(param));
    param.mode = target;
    app_set_tunnel_param_function(param);
    app_set_send_result_function(SR_OK);
    app_set_reply_parameters_function(buff->cmd, 0x01);
}

/*******************************************************************************************************
*    函 数 名: com_deal_configure_device_id
*    功能说明: com_deal_configure_device_id（业务接口实现）
*    形    参: buff
*    返 回 值: void
*******************************************************************************************************/
void com_deal_configure_device_id(com_rec_data_t *buff)
{
    struct device_param  *param  = app_get_device_param_function();
        
    /* 获取ID */
    param->id.i   = (buff->buff[0]<<16)|(buff->buff[1]<<8)|(buff->buff[2]<<0);
    
    /* 设置回传 */
    app_set_send_result_function(SR_OK);
    app_set_reply_parameters_function(buff->cmd,0x01);
    vTaskDelay(100);              // 延时10ms
    
    /* 保存（参数持久化由 save.c 写 NVS 完成） */
    app_set_save_infor_function(SAVE_FLAG_DEVICE_PARAM);
    
    vTaskDelay(100);
    eth_set_tcp_connect_reset();                /* 重启TCP连接 */
    gsm_set_module_reset_function();                /* 重启无线连接 */
}


/*
*********************************************************************************************************
*    函 数 名: com_deal_configure_onvif_carema
*    功能说明: onvif配置摄像机IP
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_configure_onvif_carema(com_rec_data_t *buff)
{

    /* 设置回传 */
    app_set_reply_parameters_function(buff->cmd,0x74);
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_camera_config
*    功能说明: 处理配置摄像头信息
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_camera_config(com_rec_data_t *buff)
{
    uint8_t num   = buff->buff[0]-1;
    uint8_t ip[4] = {0};
    int8_t  ret   = 0;
    
    ip[0] = buff->buff[1];
    ip[1] = buff->buff[2];
    ip[2] = buff->buff[3];
    ip[3] = buff->buff[4];
    
    if( ip[0] == 0 &&ip[1] == 0 &&ip[2] == 0 &&ip[3] == 0)
    {
        /* 清除指定IP */
        app_set_camera_num_function(ip,num);
        app_set_reply_parameters_function(buff->cmd,0x01);
    }
    else
    {
        IPC_Info_t *ipc_data = onvif_get_ipc_param(); // 获取onvif参数
        for(uint8_t i = 0;i<ipc_data->ipc_num && i < 10U;i++)
        {
            if(ipc_data->ipc_param[i].ip[0] == ip[0] && ipc_data->ipc_param[i].ip[1] == ip[1] && ipc_data->ipc_param[i].ip[2] == ip[2] && ipc_data->ipc_param[i].ip[3] == ip[3])
            {
                /* 设置品牌 */
                app_set_camera_num_brand_function(ipc_data->ipc_param[i].brand,num);
                break;
            }
        }

        ret = app_match_local_camera_ip(ip);
        if(ret != 0)
        {
            /* 设置回传 */
            app_set_reply_parameters_function(buff->cmd,0x74); // IP已存在
        }
        else
        {
            app_set_camera_num_function(ip,num);
            app_set_reply_parameters_function(buff->cmd,0x01);
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_camera_config
*    功能说明: 配置摄像头用户名、密码
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_camera_login(com_rec_data_t *buff)
{
    char namebuf[20] = {0};
    char pwdbuf[20]  = {0};
    int  port_num    = 0;
    uint8_t num;
    char *p1 = NULL;
    char *p2 = NULL;
    char *p3 = NULL;

    if (buff->size < 6) {
        app_set_reply_parameters_function(buff->cmd, 0x74);
        return;
    }
    num = com_hex_char_to_u8(buff->buff[0]);
    if (num < 1 || num > 6) {
        app_set_reply_parameters_function(buff->cmd, 0x74);
        return;
    }
    num -= 1;

    p1 = (char *)&buff->buff[2];
    p2 = strchr(p1, ' ');
    p3 = (p2 != NULL) ? strchr(p2 + 1, ' ') : NULL;
    if (p2 != NULL && p3 != NULL && p3 > p2 + 1) {
        if (sscanf(p1, "%19[^ ]", namebuf) == 1 &&
            sscanf(p2, " %19s", pwdbuf) == 1 &&
            sscanf(p3, " %d", &port_num) == 1) {
            app_set_camera_login_function(namebuf, pwdbuf, port_num, num);
            app_set_reply_parameters_function(buff->cmd, 0x01);
            return;
        }
    }
    app_set_reply_parameters_function(buff->cmd, 0x74);
}
/*
*********************************************************************************************************
*    函 数 名: com_del_device_name
*    功能说明: 
*    形    参: 20220416 新加配置设备名称
*    返 回 值: 
*********************************************************************************************************
*/
void com_set_device_name_function(com_rec_data_t *buff)
{
    struct device_param *param = (struct device_param *)app_get_device_param_function();
    size_t size = strnlen((const char *)buff->buff, buff->size);
    if (size > sizeof(param->name) - 1) size = sizeof(param->name) - 1;

    memset(param->name, 0, sizeof(param->name));
    if (size == 0) {
        app_set_reply_parameters_function(buff->cmd, 0x74);
    } else {
        memcpy(param->name, buff->buff, size);
        app_set_save_infor_function(SAVE_FLAG_DEVICE_PARAM);
        app_set_reply_parameters_function(buff->cmd, 0x01);
    }
}

/*
*********************************************************************************************************
*    函 数 名: com_set_threshold_params_function
*    功能说明: 设置阈值
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_set_threshold_params_function(com_rec_data_t *buff)
{    
    uint16_t data[5]={0};
    
    data[0] = (buff->buff[0]<<8|buff->buff[1]); // 前2个字节
    data[1] = (buff->buff[2]<<8|buff->buff[3]); // 前2个字节
    data[2] = (buff->buff[4]<<8|buff->buff[5]); // 前2个字节
    data[3] = (buff->buff[7]);
    data[4] = (buff->buff[8]<<8|buff->buff[9]);
    
    app_set_vol_current_param(data);    /* 存储 */
    app_set_reply_parameters_function(buff->cmd,0x01);
}

/*
*********************************************************************************************************
*    函 数 名: com_set_carema_search_mode_function
*    功能说明: 设置搜索模式
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_set_carema_search_mode_function(com_rec_data_t *buff)
{	
	uint8_t  mode  = buff->buff[0];

	if((mode==0)||(mode > 3))
	{
		app_set_reply_parameters_function(buff->cmd,0x74);		/* 设置回传 */
	}
	else
	{
		app_set_carema_search_mode_function(mode,1);
		app_set_reply_parameters_function(buff->cmd,0x01);		/* 设置回传 */
	}
}
/*
*********************************************************************************************************
*    函 数 名: com_deal_fan_temp_parmaeter
*    功能说明: 处理风扇温度
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_fan_temp_parmaeter(com_rec_data_t *buff)
{
    int8_t data[2] = {0};
    
    data[0] = buff->buff[0];
    data[1] = buff->buff[1];
    
    app_set_fan_param_function(data);

    /* 设置回传 */
    app_set_reply_parameters_function(buff->cmd,0x01);
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_fan_humi_param
*    功能说明: 设置风扇启动湿度参数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_fan_humi_param(com_rec_data_t *buff)
{
    uint8_t data[2] = {0};
    
    data[0] = buff->buff[0];
    data[1] = buff->buff[1];
    
    app_set_fan_humi_param_function(data);
    app_set_reply_parameters_function(buff->cmd,0x01);
}

/*
*********************************************************************************************************
*    函 数 名: com_set_next_report_time
*    功能说明: 设置上报间隔时间
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_set_next_report_time(com_rec_data_t *buff)
{
    uint8_t  sel  = buff->buff[0];
    uint16_t time = (buff->buff[1]<<8|buff->buff[2]);

    if(time == 0)
    {
        /* 设置回传 */
        app_set_reply_parameters_function(buff->cmd,0x74);
    }
    else
    {
        app_set_next_report_time_other(time,sel);
        /* 设置回传 */
        app_set_reply_parameters_function(buff->cmd,0x01);
    }
    
}

/*
*********************************************************************************************************
*    函 数 名: com_set_next_ping_time
*    功能说明: 设置ping的时间间隔
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_set_next_ping_time(com_rec_data_t *buff)
{
    uint16_t time       = (buff->buff[0]<<8|buff->buff[1]); // 前2个字节
    uint8_t     time_dev = buff->buff[2];                      // 后1个字节
    
    if(time == 0)
    {
        /* 设置回传 */
        app_set_reply_parameters_function(buff->cmd,0x74);
    }
    else
    {
        /* 保存参数 */
        app_set_next_ping_time(time, time_dev);
        
        /* 设置回传 */
        app_set_reply_parameters_function(buff->cmd,0x01);
    }
}

/*
*********************************************************************************************************
*    函 数 名: com_set_network_delay_time
*    功能说明: // 配置网络延时时间          20220308
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_set_network_delay_time(com_rec_data_t *buff)
{
    uint8_t     time = buff->buff[0];                
    
    if(time == 0)
    {
        app_set_reply_parameters_function(buff->cmd,0x74);        /* 设置回传 */
    }
    else
    {
        app_set_network_delay_time(time);        /* 保存参数 */
        app_set_reply_parameters_function(buff->cmd,0x01);        /* 设置回传 */
    }
}

/*
*********************************************************************************************************
*    函 数 名: com_set_device_password
*    功能说明: 设置密码
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_set_device_password(com_rec_data_t *buff)
{
    struct device_param  *device = app_get_device_param_function();
    memset(device->password,0,sizeof(device->password));
    sprintf((char*)device->password,DEFALUT_PASSWORD);
    device->default_password = 1; // 默认开机需要修改密码
    
    app_set_save_infor_function(SAVE_FLAG_DEVICE_PARAM);    /* 存储 */
    app_set_reply_parameters_function(buff->cmd,0x01);    /* 设置回传 */    
    
}

/*
*********************************************************************************************************
*    函 数 名: com_set_main_ping_ip
*    功能说明: 设置主机pingip
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_set_main_ping_ip(com_rec_data_t *buff)
{
    uint8_t ip[8];
    
    ip[0] = buff->buff[0];
    ip[1] = buff->buff[1];
    ip[2] = buff->buff[2];
    ip[3] = buff->buff[3];
    
    ip[4] = buff->buff[4];
    ip[5] = buff->buff[5];
    ip[6] = buff->buff[6];
    ip[7] = buff->buff[7];
    
    app_set_main_network_ping_ip(ip);
    
    /* 设置回传 */
    app_set_reply_parameters_function(buff->cmd,0x01);    
}

/*
*********************************************************************************************************
*    函 数 名: com_set_work_time
*    功能说明: 配置箱门、补光灯工作时间段
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_set_work_time(com_rec_data_t *buff,uint8_t mode)
{
    int time[4]        = {0};
    uint16_t temp[2] = {0};

    sscanf((char*)buff->buff,"%d:%d-%d:%d",&time[0],&time[1],&time[2],&time[3]);
    for(uint8_t i=0;i<4;i++)
    {
        if(time[i] < 0)
            time[i] = 0;    
    }
    if(time[0] > 23)
        time[0] = 23;

    if(time[2] > 23)
        time[2] = 23;
    
    if(time[1] > 59)
        time[1] = 59;

    if(time[3] > 59)
        time[3] = 59;
    
    temp[0] = time[0]*60+time[1];
    temp[1] = time[2]*60+time[3];
    if(mode == 0)
        app_set_door_time_function(temp);
    else
        app_set_fill_light_function(temp);
    app_set_reply_parameters_function(buff->cmd,0x01);
}
/*
*********************************************************************************************************
*    函 数 名: com_set_threshold_params_function
*    功能说明: 设置阈值
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_set_network_reload(com_rec_data_t *buff)
{    
    uint16_t data[2]={0};
    
    data[0] = buff->buff[0]; // 1个字节
    data[1] = buff->buff[1]; // 1个字节
    
    app_set_network_reload_param(data);    /* 存储 */
    app_set_reply_parameters_function(buff->cmd,0x01);
    
}
/************************************************************
* Function name	: com_deal_configure_snmp_oid
* Description	: 配置OID
* Parameter		: len 数据长度
* Return		: 
************************************************************/
void com_deal_configure_snmp_oid(com_rec_data_t *buff, uint8_t len)
{
    snmp_oid_t *snmp = (snmp_oid_t *)app_get_snmp_oid_function();
    uint8_t ber_buf[32] = {0};
    uint8_t ber_len = 0;
    uint8_t grp, idx;
    uint16_t copy_len, max_col = 0;
    char *oid_str = NULL;
    uint8_t *ber_dst = NULL;
    uint8_t *ber_len_dst = NULL;
    uint32_t ber_cap = 0;

    if (len < 3 || buff->size < 2) {
        app_set_reply_parameters_function(buff->cmd, 0x74);
        return;
    }
    grp = buff->buff[0];
    if (buff->buff[1] == 0) {
        app_set_reply_parameters_function(buff->cmd, 0x74);
        return;
    }
    idx = buff->buff[1] - 1;
    if (grp <= 2) max_col = IPC_OID_MAX;
    else if (grp == 3) max_col = ONV_OID_MAX;
    else if (grp == 4) max_col = SW_OID_MAX;
    else { app_set_reply_parameters_function(buff->cmd, 0x74); return; }
    if (idx >= max_col) {
        app_set_reply_parameters_function(buff->cmd, 0x74);
        return;
    }
    copy_len = len - 2;
    if (copy_len > 39) copy_len = 39;
    if (copy_len > (uint16_t)(buff->size - 2)) copy_len = buff->size - 2;
    if (grp <= 2) {
        oid_str = snmp->ipc_oid[grp][idx];
        ber_cap = sizeof(snmp->ipc_oid_ber[0][0]); ber_dst = snmp->ipc_oid_ber[grp][idx]; ber_len_dst = &snmp->ipc_ber_len[grp][idx];
    } else if (grp == 3) {
        oid_str = snmp->onv_oid[0][idx];
        ber_cap = sizeof(snmp->onv_oid_ber[0][0]); ber_dst = snmp->onv_oid_ber[0][idx]; ber_len_dst = &snmp->onv_ber_len[0][idx];
    } else {
        oid_str = snmp->switch_oid[0][idx];
        ber_cap = sizeof(snmp->switch_oid_ber[0][0]); ber_dst = snmp->switch_oid_ber[0][idx]; ber_len_dst = &snmp->switch_ber_len[0][idx];
    }
    memset(oid_str, 0, 40);
    memcpy(oid_str, buff->buff + 2, copy_len);
    ber_len = snmp_oid_str_to_ber((const char *)oid_str, ber_buf, 32);
    if (ber_len > 0 && ber_len <= ber_cap) {
        memset(ber_dst, 0, ber_cap);
        memcpy(ber_dst, ber_buf, ber_len);
        *ber_len_dst = ber_len;
    }
    app_set_save_infor_function(SAVE_FLAG_SNMP_OID);
    app_set_reply_parameters_function(buff->cmd, 0x01);
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_upload_file_function
*    功能说明: 文件上传
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_upload_file_function(com_rec_data_t *buff)
{
    ESP_LOGD(TAG,"[UPLOAD] cmd received, mode=%d update=%d\n",
                 upload_get_mode_function(), update_get_mode_function());
    /* 更新与上传互斥，任一进行中则拒绝 */
    if((upload_get_mode_function() != UPLOAD_MODE_NULL) || (update_get_mode_function() != UPDATE_MODE_NULL))
    {
        app_set_reply_parameters_function(buff->cmd,0x77);  // 错误，正在上传或更新
        ESP_LOGD(TAG,"[UPLOAD] busy, reject (0x77)\n");
    }
    else
    {
#if (configUSE_ECM_COMM == 1)
        /* ECM 模式下 4G 是 USB 网卡, 日志上报必须走 lwIP, 不再走 AT/GPRS 指令通道 */
        if(gsm_get_network_connect_status_function() != 0)
        {
            upload_set_upload_mode(UPLOAD_MODE_LWIP);
        }
        else
            ESP_LOGD(TAG,"gsm is not connect!!!\n");
#else
        if(gsm_get_network_connect_status_function() != 0)
            upload_set_upload_mode(UPLOAD_MODE_GPRS);
        else
            ESP_LOGD(TAG,"gsm is not connect!!!\n");
#endif

        if(eth_get_tcp_status() == LWIP_TCP_CONNECT)
            upload_set_upload_mode(UPLOAD_MODE_LWIP);
        else
            ESP_LOGD(TAG,"eth is not connect!!!\n");

        ESP_LOGD(TAG,"[UPLOAD] mode set to %d (0=NULL,1=LWIP,2=GPRS)\n", upload_get_mode_function());
    }
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_camera_snapshot_function
*    功能说明: 平台远程抓拍指令(0xB0)处理：触发 USB 摄像头拍照、图片存 SD 卡并上传平台；
*              抓拍与上传在 camera_photo 后台任务异步执行，本函数立即回复平台受理结果。
*    形    参: buff : 接收指令数据
*    返 回 值: 无
*********************************************************************************************************
*/
void com_deal_camera_snapshot_function(com_rec_data_t *buff)
{
#if (configUSE_UVC == 1)
    int ret = camera_photo_trigger(CAMERA_PHOTO_SRC_PLATFORM);
    if (ret == 0)
    {
        app_set_send_result_function(SR_OK);
        app_set_reply_parameters_function(buff->cmd, 0x01);     /* 已受理，后台执行抓拍上传 */
        ESP_LOGI("com", "camera snapshot cmd (0xB0) accepted");
    }
    else if (ret == -1)
    {
        app_set_send_result_function(SR_ERROR);
        app_set_reply_parameters_function(buff->cmd, 0x77);     /* 忙：正在抓拍或上传 */
    }
    else
    {
        app_set_send_result_function(SR_ERROR);
        app_set_reply_parameters_function(buff->cmd, CR_CONFIG_ERROR); /* 摄像头未就绪 */
    }
#else
    app_set_send_result_function(SR_ERROR);
    app_set_reply_parameters_function(buff->cmd, CR_CONFIG_ERROR);
#endif
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_configure_rs485_format
*    功能说明: 配置485数据格式
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_configure_rs485_format(com_rec_data_t *buff)
{
    rs485_config_t *config = (rs485_config_t *)dtu_get_rs485_config_function();
    rs485_config_t new_config = {0};
    union { uint8_t bytes[4]; float value; } converter;

    if (buff->size < 10 || config == NULL) {
        app_set_reply_parameters_function(buff->cmd, 0x74);
        return;
    }
    new_config.baudrate = ((uint32_t)buff->buff[0] << 24) | ((uint32_t)buff->buff[1] << 16) |
                          ((uint32_t)buff->buff[2] << 8) | buff->buff[3];
    new_config.data_bits = buff->buff[4];
    new_config.parity = buff->buff[5];
    converter.bytes[0] = buff->buff[6];
    converter.bytes[1] = buff->buff[7];
    converter.bytes[2] = buff->buff[8];
    converter.bytes[3] = buff->buff[9];
    new_config.stop_bits = converter.value;

    if ((new_config.baudrate < 1200 || new_config.baudrate > 115200) ||
        (new_config.data_bits < 5 || new_config.data_bits > 8) ||
        (new_config.parity > 2) ||
        (new_config.stop_bits != 1.0f && new_config.stop_bits != 1.5f && new_config.stop_bits != 2.0f)) {
        app_set_reply_parameters_function(buff->cmd, 0x74);
        return;
    }

    if (config->baudrate == new_config.baudrate &&
        config->data_bits == new_config.data_bits &&
        config->parity == new_config.parity &&
        config->stop_bits == new_config.stop_bits) {
        app_set_reply_parameters_function(buff->cmd, 0x01);
        return;
    }

    *config = new_config;
    app_set_reply_parameters_function(buff->cmd, 0x01);
    app_set_save_infor_function(SAVE_FLAG_RS485_CONFIG);
    if (dtu_config_sem != NULL) {
        xSemaphoreGive(dtu_config_sem);
    }
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_configure_rs485_uostream
*    功能说明: 配置485发送数据队列
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_configure_rs485_uostream(com_rec_data_t *buff)
{
#if (configUSE_RS485_TRANSPARENT == 1)
	uint16_t data_len = buff->size;  // 获取数据长度

	// 1. 检查数据长度是否有效
	if(data_len <= 0 || data_len > 256) // 限制最大数据长度为256字节
	{
		// 数据长度无效，返回错误
		app_set_reply_parameters_function(buff->cmd, 0x74);
		return;
	}
	
	// 2. 将下发的命令数据放入发送队列
	if(dtu_transmit_enqueue(buff->buff, data_len) != pdTRUE)
	{
		// 发送队列已满，返回错误
		app_set_reply_parameters_function(buff->cmd, 0x74);
	}	
	else
	{	
	}
#else
	/* 485 透传功能关闭：直接回复错误，避免下发数据被静默丢弃 */
	app_set_reply_parameters_function(buff->cmd, 0x74);
#endif  /* configUSE_RS485_TRANSPARENT */
}
/*
*********************************************************************************************************
*    函 数 名: com_deal_ack_parameter
*    功能说明: 处理回复数据
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_deal_ack_parameter(com_rec_data_t *buff)
{
    uint8_t error = buff->buff[0];

#if (COMM_LOG_ACK == 1)
    ESP_LOGI(TAG, "cmd=0x%02X", (unsigned)buff->cmd);
#endif

    if(error == 0x01)
        app_set_send_result_function(SR_OK);
    else
        app_set_send_result_function(SR_ERROR);
}
/*
*********************************************************************************************************
*    函 数 名: com_query_processing_function
*    功能说明: 查询处理函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_query_processing_function(uint8_t cmd, uint8_t* data)
{
    if(cmd == CR_QUERY_PING_INFO)          // 查询Ping信息
    {
        eth_set_ping_ip_address(data);
    }
	app_set_com_send_flag_function(cmd,data[0]);
}

/*
*********************************************************************************************************
*    函 数 名: com_recevie_function_init
*    功能说明: 通信接收初始化函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void com_recevie_function_init(void)
{
    memset(sg_parser, 0, sizeof(sg_parser));
    sg_rx_q = xQueueCreate(COM_RX_Q_DEPTH, sizeof(com_frame_t));
    configASSERT(sg_rx_q != NULL);
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_main_function
*    功能说明: 通信接收处理函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
static int8_t com_deal_frame(com_frame_t *frame)
{
    struct device_param *device     = app_get_device_param_function();
    com_rec_data_t      recdata_t   = {0};
    uint32_t             temp       = 0;
#if (configUSE_DEVICE_TYPE == 1)
    uint16_t            device_type = 0;
#endif
    uint8_t            *rec_buff    = frame->buf;
    uint16_t            size        = frame->len;
    uint8_t             crc         = 0;
    uint8_t             ret         = 0;

    recdata_t.src = frame->src;
    app_set_reply_src(frame->src);   /* 记录来源通道, ACK/查询响应原路返回 */

    if(size != 0)
    {
#if (configUSE_DEVICE_TYPE == 1)
        recdata_t.cmd = (size > 8) ? rec_buff[8] : 0;
        if(size < 21 || size > COM_FRAME_MAX || (uint32_t)rec_buff[17] + 21U != size)
        {
            ret = CR_CHECK_ERROR;
            app_set_reply_parameters_function(recdata_t.cmd, ret);
            goto __ERROR;
        }
#else
        if(size < 19 || size > COM_FRAME_MAX)
        {
            ret = CR_CHECK_ERROR;
            goto __ERROR;
        }
#endif
        /* 校验CRC:去除crc校验与数据尾 */
        crc = calc_crc8(&rec_buff[2],size-5);
        if(crc != rec_buff[size-3])
        {
            /* CRC校验错误 */
            ret = CR_CHECK_ERROR;
            app_set_reply_parameters_function(recdata_t.cmd,ret);
            goto __ERROR;
        }
        rec_buff[size-3] = 0; // 将CRC校验对应的数据直接转换为字符串尾
        
        /* 获取版本 */
        recdata_t.version = rec_buff[2];
        
        /* 数据版本 */
        if(recdata_t.version != COM_DATA_VERSION)
        {
            /* 数据版本错误 */
            goto __ERROR;
        }
        
#if (configUSE_DEVICE_TYPE == 1)
        /* 获取设备类型 */
        device_type = (rec_buff[3] << 8) | rec_buff[4];
        /* 获取ID */
        recdata_t.id = (rec_buff[5] << 16) | (rec_buff[6] << 8) | (rec_buff[7] << 0);
        /* 获取指令类型 */
        recdata_t.cmd = rec_buff[8];

        /* 设备类型验证 */
        if(device_type != DEVICE_TYPE)
        {
            ret = CR_DEVICE_NUMBER_ERROR;
            app_set_reply_parameters_function(recdata_t.cmd,ret);
            goto __ERROR;
        }

        /* ID验证 */
        if(recdata_t.id != device->id.i && recdata_t.cmd != CONFIGURE_NOW_TIME)
        {
            /* ID错误 */
            ret = CR_DEVICE_NUMBER_ERROR;
            app_set_reply_parameters_function(recdata_t.cmd,ret);
            goto __ERROR;
        }

        /* 获取请求标识码 */
        temp = rec_buff[9];
        temp = (temp<<8)|rec_buff[10];
        temp = (temp<<8)|rec_buff[11];
        temp = (temp<<8)|rec_buff[12];
        sg_comqn_t.qn1 = temp;
        temp = rec_buff[13];
        temp = (temp<<8)|rec_buff[14];
        temp = (temp<<8)|rec_buff[15];
        temp = (temp<<8)|rec_buff[16];
        sg_comqn_t.qn2 = temp;
        /* 获取长度 */
        recdata_t.size = rec_buff[17];
        /* 获取内容 */
        recdata_t.buff = &rec_buff[18];
#else
        /* 获取ID */
        recdata_t.id = (rec_buff[3] << 16) | (rec_buff[4] << 8) | (rec_buff[5] << 0);
        /* 获取指令类型 */
        recdata_t.cmd = rec_buff[6];

        /* ID验证 */
        if(recdata_t.id != device->id.i && recdata_t.cmd != CONFIGURE_NOW_TIME)
        {
            /* ID错误 */
            ret = CR_DEVICE_NUMBER_ERROR;
            app_set_reply_parameters_function(recdata_t.cmd,ret);
            goto __ERROR;
        }

        /* 获取请求标识码 */
        temp = rec_buff[7];
        temp = (temp<<8)|rec_buff[8];
        temp = (temp<<8)|rec_buff[9];
        temp = (temp<<8)|rec_buff[10];
        sg_comqn_t.qn1 = temp;
        temp = rec_buff[11];
        temp = (temp<<8)|rec_buff[12];
        temp = (temp<<8)|rec_buff[13];
        temp = (temp<<8)|rec_buff[14];
        sg_comqn_t.qn2 = temp;
        /* 获取长度 */
        recdata_t.size = rec_buff[15];
        /* 获取内容 */
        recdata_t.buff = &rec_buff[16];
#endif
#if (COMM_LOG_RX == 1)
        ESP_LOGI(TAG, "cmd=0x%02X", (unsigned)recdata_t.cmd);
#endif
        /* 根据命令解析数据 */
        switch(recdata_t.cmd)
        {
            /* 配置指令 */
            case CONFIGURE_SERVER_DOMAIN_NAME:  // 设置服务器信息
                com_deal_configure_server_domain_name(&recdata_t);
                break;
            case CONFIGURE_LOCAL_NETWORK:         // 设置本地网络信息
                com_deal_configure_local_network(&recdata_t);
                break;
            case CONFIGURE_CAMERA_CONFIG:        // 设置摄像头IP
                com_deal_camera_config(&recdata_t);
                break;
            case CONFIGURE_IPC_LOGIN_INFO:        // 设置摄像头用户名、密码  20220329
                com_deal_camera_login(&recdata_t);
                break;
            case CONFIGURE_FAN_PARAMETER:        // 设置风扇温度
                com_deal_fan_temp_parmaeter(&recdata_t);
                break;
            case CONFIGURE_HEART_TIME:            // 设置上报时间
                com_set_next_report_time(&recdata_t);
                break;
            case CONFIGURE_PING_INTERVAL:        // 设置ping间隔时间
                com_set_next_ping_time(&recdata_t);
                break;
            case CONFIGURE_NETWORK_DELAY:        // 配置网络延时时间          20220308
                com_set_network_delay_time(&recdata_t);
                break;
            case CONFIGURE_MAIN_NETWORK_IP:     // 设置主网络
                com_set_main_ping_ip(&recdata_t);
                break;
            case CONFIGURE_FAN_HUMI:            // 设置风扇湿度
                com_deal_fan_humi_param(&recdata_t);
                break;
            case CONFIGURE_SERVER_MODE:         // 配置网络连接模式
                com_deal_configure_server_mode(&recdata_t);
                break;
            case CONFIGURE_UPDATE_SYSTEM:        // 启用系统更新
                com_deal_update_system_function(&recdata_t);
                break;
            case CONFIGURE_NOW_TIME:                 // 配置当前时间
                com_set_now_time_function(&recdata_t);
                break;
            case CONFIGURE_DEVICE_NAME:              // 设置设备名称
                com_set_device_name_function(&recdata_t);
                break;
            case CONFIGURE_THRESHOLD_PARAMS:        // 配置阈值 
                com_set_threshold_params_function(&recdata_t);
                break;
            case CONFIGURE_SEARCH_MODE:          // 配置搜索模式
                com_set_carema_search_mode_function(&recdata_t);
                break;
            case CONFIGURE_DEVICE_ID:             // 设置设备ID  20231026
                com_deal_configure_device_id(&recdata_t);
                break;
            case CONFIGURE_TUNNEL_PARAM:          // 配置隧道转发参数
                com_deal_configure_tunnel_param(&recdata_t);
                break;
            case CONFIGURE_TUNNEL_CHANNEL:        // 配置隧道转发通道
                com_deal_configure_tunnel_channel(&recdata_t);
                break;
            case CONFIGURE_ONVIF_CAREMA:          // 搜索协议配置摄像机IP  20240201
                com_deal_configure_onvif_carema(&recdata_t);
                break;
            case CONFIGURE_FILL_LIGHT_TIME:        // 设置补光灯时间
                com_set_work_time(&recdata_t,1);
                break;
            case CONFIGURE_DOOR_TIME:              // 设置箱门时间
                com_set_work_time(&recdata_t,0);
                break;    
            case CONFIGURE_NETWOR_RELOAD:  // 配置网络传输设备电源
                com_set_network_reload(&recdata_t);
                break;                
            case CONFIGURE_SNMP_OID:  // 配置SNMP OID
                com_deal_configure_snmp_oid(&recdata_t,recdata_t.size);
                break;            
            case CONFIGURE_UPLOAD_FILE:        // 文件上传
                com_deal_upload_file_function(&recdata_t);
                break;
            case CONFIGURE_CAMERA_SNAPSHOT:    // USB摄像头抓拍并上传平台(0xB0)
                com_deal_camera_snapshot_function(&recdata_t);
                break;
			case CONFIGURE_RS485_DATA_FORMAT: 		// 配置485数据格式
				com_deal_configure_rs485_format(&recdata_t);
				break;
			case CONFIGURE_RS485_UOSTREAM: 	// 配置485透传
				com_deal_configure_rs485_uostream(&recdata_t);
                break;
            case CONFIGURE_ERASE_PARAMETER:       // 恢复出厂参数(D1)
                app_set_reset_function();
                app_set_reply_parameters_function(recdata_t.cmd, 0x01);
                break;
            case CONTROL_FILL_LIGHT:               // P4 无补光灯/加热器硬件，明确回不支持
            case CONTROL_HEATING:
            case CONFIGURE_HEATING_PARAM:
                app_set_reply_parameters_function(recdata_t.cmd, 0x74);
                break;

            /* 查询指令 */
            case CR_QUERY_CONFIG:               // 查询设备当前参数设置 - 对应上传查询配置
            case CR_QUERY_INFO:                 // 立即上报设备状态        - 正常上报
            case CR_QUERY_SOFTWARE_VERSION:     // 查询设备软件版本号
            case CR_QUERY_IPC_IP:               // 查询摄像机IP地址    20220329
            case CR_QUERY_IPC_INFO:             // 查询摄像机相关参数  20220329
            case CR_QUERY_SNMP_INFO:
            case CR_QUERY_PING_INFO:                
                sg_comqn_t.flag = 1;
                com_query_processing_function(recdata_t.cmd,recdata_t.buff);
                break;
            
            /* 操作指令 */
            case CR_SINGLE_CAMERA_CONTROL:
            case CR_POWER_RESETART:
            case CR_GPRS_NETWORK_RESET:
            case CR_LWIP_NETWORK_RESET:
            case CR_GPRS_NETWORK_V_RESET:
                app_set_sys_opeare_function(recdata_t.cmd,(recdata_t.size >= 1) ? recdata_t.buff[0] : 0);
                break;

            case CR_IPC_REBOOT:            // 0xDB：参考与 T113 均未实现该协议项，明确回执行失败，不静默吞帧
            case CONTROL_FAN:              // 0xC1 风扇启停：本机无风扇接口，明确回失败不假回成功
                app_set_reply_parameters_function(recdata_t.cmd, 0x74);
                break;

            /* 0xC4 控制电源接口：[通道 1~3, 动作 1=开/2=断/3=重启] → 控制板 0xD1 */
            case CONTROL_OUT_PWR:
            {
                int rc = -1;
                if (recdata_t.size >= 2U)
                {
                    rc = app_power_ctrl_function(recdata_t.buff[0], recdata_t.buff[1]);
                }
                app_set_reply_parameters_function(recdata_t.cmd, (rc == 0) ? 0x01 : 0x74);
            }
            break;
            
            default:
                com_deal_ack_parameter(&recdata_t);
                break;
        }
    } 
    else 
        size = 0;
    
    return ret;
__ERROR:
    ESP_LOGD(TAG,"com_deal_cmd error\n");
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: com_deal_main_function
*    功能说明: 通信接收处理主函数(事件驱动:阻塞等待帧队列, 有帧即处理, 消除轮询延迟)
*    形    参: 无
*    返 回 值: 处理结果
*********************************************************************************************************
*/
int8_t com_deal_main_function(void)
{
    com_frame_t frame;

    if(sg_rx_q == NULL)
    {
        vTaskDelay(pdMS_TO_TICKS(10));
        return 0;
    }

    /* 阻塞等待一帧, 最长10ms; 帧到达即刻唤醒处理 */
    if(xQueueReceive(sg_rx_q, &frame, pdMS_TO_TICKS(10)) == pdTRUE)
    {
        return com_deal_frame(&frame);
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: com_rx_feed
*    功能说明: 生产者接口:将某通道收到的原始字节喂入该通道独立的组帧状态机,
*              组满一整帧后打上来源通道标签投递到帧队列(多生产者安全)
*    形    参: @ch  : 来源通道 com_channel_e
*              @data: 原始字节缓冲
*              @len : 字节数
*    返 回 值: 无
*********************************************************************************************************
*/
void com_rx_feed(com_channel_e ch, uint8_t *data, uint16_t len)
{
    com_parser_t *p;
    com_frame_t   frame;
    uint16_t      i;
    uint8_t       d;

    if(ch >= COM_CH_MAX || data == NULL || len == 0)
        return;

    p = &sg_parser[ch];

    /* 帧间超时:距上次收到字节过久则丢弃半截帧(替代原1ms递减的 com_queue_time_function) */
    if(p->pos != 0 && ((uint32_t)(esp_timer_get_time() / 1000) - p->last_tick) > COM_FRAME_CUTDOWN_MS)
    {
        g_com_rx_stale++;
        p->pos = 0;
    }
    p->last_tick = (uint32_t)(esp_timer_get_time() / 1000);

    for(i = 0; i < len; i++)
    {
        d = data[i];
        p->head = (uint16_t)((p->head << 8) | d);

        /* 未对齐帧头前, 持续滑动查找帧头 */
        if(p->pos == 0 && p->head != COM_REC_HAED_HEX)
            continue;

        /* 补齐帧头第一个字节 */
        if(p->pos == 0)
        {
            p->buf[p->pos++] = (COM_REC_HAED_HEX >> 8) & 0xff;
            p->body_size = 0;
        }

#if (configUSE_DEVICE_TYPE == 1)
        if(p->pos == (9 + 8)) p->body_size = d;
#else
        if(p->pos == (7 + 8)) p->body_size = d;
#endif

        if(p->pos < COM_FRAME_MAX)
        {
            p->buf[p->pos++] = d;
        }
        else
        {
            /* 超出缓冲, 丢弃复位 */
            p->pos = 0; p->tail = 0; p->body_size = 0;
            g_com_rx_oversize++;
            continue;
        }

        p->tail = (uint16_t)((p->tail << 8) | d);

        /* 帧尾匹配且长度足够 → 得到完整帧 */
#if (configUSE_DEVICE_TYPE == 1)
        if(p->tail == COM_TAIL_HEX && ((p->body_size + 21) <= p->pos))
#else
        if(p->tail == COM_TAIL_HEX && ((p->body_size + 19) <= p->pos))
#endif
        {
            frame.src = (uint8_t)ch;
            frame.len = p->pos;
            memcpy(frame.buf, p->buf, p->pos);
            g_com_rx_frames++;
            if(sg_rx_q != NULL)
            {
                if(xQueueSend(sg_rx_q, &frame, 0) != pdPASS)
                {
                    g_com_rx_qfull++;
                }
            }
            p->pos = 0; p->tail = 0; p->body_size = 0;
            continue;
        }

        /* 协议数据出错(已达预期长度却无帧尾) */
#if (configUSE_DEVICE_TYPE == 1)
        if((21 + p->body_size) <= p->pos)
#else
        if((19 + p->body_size) <= p->pos)
#endif
        {
            p->pos = 0; p->tail = 0; p->body_size = 0;
            g_com_rx_resync++;
        }
    }
}

/******************************************  (END OF FILE)  **********************************************/
