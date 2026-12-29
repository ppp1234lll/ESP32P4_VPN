/*
*********************************************************************************************************
*    函 数 名: ONVIF HTTP/SOAP 报文封装
*    功能说明: onvif_agree.c（移植自参考工程 onvif_agree.c，含 WS-Security UsernameToken 摘要鉴权 XML）
*    形    参: V1.0
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植到 LWIP/onvif：去掉 mymalloc(SRAMIN,..) 改标准 malloc/free 并做空指针检查；
*                                     UTC 时间改用 time(NULL)+gmtime_r 计算（修正参考跨日/跨月 hour<8 减 8 溢出错误）
*********************************************************************************************************
*/
#include "main.h"
#include "onvif_agree.h"
#include "onvif_digest.h"
#include "onvif_deal.h"

/*
*********************************************************************************************************
*    函 数 名: onvif_http_head
*    功能说明: 生成 ONVIF SOAP HTTP POST 请求头
*    形    参: buf-输出 ip/port-目标地址 onvif_cmd-方法名 xml_len-XML 长度 sort-0设备/1媒体 brand-品牌
*    返 回 值: HTTP 头字节长度
*********************************************************************************************************
*/
int onvif_http_head(char *buf, char *ip, int port, char *onvif_cmd, int xml_len, uint8_t sort, uint8_t brand)
{
    int str_len = 0;
    str_len = sprintf(buf, "POST /onvif/");
    if (sort == 1) {
        if (brand == 1) str_len += sprintf(buf + str_len, "media2_service");
        else str_len += sprintf(buf + str_len, "Media");
    } else if (sort == 0) {
        str_len += sprintf(buf + str_len, "device_service");
    }

    str_len += sprintf(buf + str_len, " HTTP/1.1\r\nContent-Type: application/soap+xml; charset=utf-8; action=\"");
    if (sort == 1) str_len += sprintf(buf + str_len, "http://www.onvif.org/ver10/media/wsdl/");
    else if (sort == 0) str_len += sprintf(buf + str_len, "http://www.onvif.org/ver10/device/wsdl/");
    str_len += sprintf(buf + str_len, "%s\"\r\n", onvif_cmd);
    str_len += sprintf(buf + str_len, "Host: %s:%d\r\n", ip, port);
    str_len += sprintf(buf + str_len, "Content-Length: %d\r\n", xml_len);
    str_len += sprintf(buf + str_len, "Accept-Encoding: gzip, deflate\r\n");
    str_len += sprintf(buf + str_len, "Connection: Close\r\n\r\n");
    return str_len;
}

/*
*********************************************************************************************************
*    函 数 名: onvif_xml
*    功能说明: 生成带 UsernameToken 的 SOAP XML 请求体
*    形    参: buf-输出 user_name/password-鉴权口令 onvif_cmd-方法名 sort-类型 brand-品牌
*    返 回 值: XML 字节长度
*********************************************************************************************************
*/
int onvif_xml(char *buf, char *user_name, char *password, char *onvif_cmd, uint8_t sort, uint8_t brand)
{
    int str_len = 0;
    char nonce_buf[NONCE_B64_LENGTH] = {0};
    char created_buf[CREATED_LENGTH] = {0};
    char pwd_digest_buf[PASSWORD_LENGTH] = {0};
    char token_buf[64] = {0};
    char *time_buf = NULL;

    onvif_get_token_function(token_buf);
    GetNonce(nonce_buf);
    GetCreated(created_buf);
    GetPasswordDigest(nonce_buf, created_buf, password, pwd_digest_buf);

    time_buf = (char *)malloc(480);
    if (time_buf == NULL) return 0;
    memset(time_buf, 0, 480);

    str_len = sprintf(buf, "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\">");
    str_len += sprintf(buf + str_len, "<s:Header>");
    str_len += sprintf(buf + str_len, "<Security s:mustUnderstand=\"1\" xmlns=\"http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-secext-1.0.xsd\">");
    str_len += sprintf(buf + str_len, "<UsernameToken><Username>%s</Username>", user_name);
    str_len += sprintf(buf + str_len, "<Password Type=\"http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-username-token-profile-1.0#PasswordDigest\">%s</Password>", pwd_digest_buf);
    str_len += sprintf(buf + str_len, "<Nonce EncodingType=\"http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-soap-message-security-1.0#Base64Binary\">%s</Nonce>", nonce_buf);
    str_len += sprintf(buf + str_len, "<Created xmlns=\"http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-utility-1.0.xsd\">%s</Created>", created_buf);
    str_len += sprintf(buf + str_len, "</UsernameToken></Security></s:Header>");
    str_len += sprintf(buf + str_len, "<s:Body xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" xmlns:xsd=\"http://www.w3.org/2001/XMLSchema\">");
    str_len += sprintf(buf + str_len, "<%s", onvif_cmd);

    if (strcmp(onvif_cmd, "SetSystemDateAndTime") == 0) {
        str_len += sprintf(buf + str_len, " xmlns=\"http://www.onvif.org/ver10/device/wsdl\">");
        onvif_time_str_create(time_buf);
        str_len += sprintf(buf + str_len, "%s", time_buf);
    } else if (sort == 1) {
        if ((strcmp(onvif_cmd, "GetOSDs") == 0) && (strcmp(sg_ipc_param.device.manufacturer, "Tiandy Tech") == 0)) {
            str_len += sprintf(buf + str_len, " xmlns=\"http://www.onvif.org/ver10/media/wsdl\">");
            str_len += sprintf(buf + str_len, "<ConfigurationToken>%s</ConfigurationToken></GetOSDs>", token_buf);
        } else {
            str_len += sprintf(buf + str_len, " xmlns=\"http://www.onvif.org/ver10/media/wsdl\"/>");
        }
    } else if (sort == 0) {
        str_len += sprintf(buf + str_len, " xmlns=\"http://www.onvif.org/ver10/device/wsdl\"/>");
    }
    str_len += sprintf(buf + str_len, "</s:Body></s:Envelope>");

    free(time_buf);
    return str_len;
}

/*
*********************************************************************************************************
*    函 数 名: onvif_agreement_create
*    功能说明: 拼接 HTTP 头与 XML 体为完整请求报文
*    形    参: buf-输出缓冲(建议 >=1700B) onvif_cmd-方法名 ip/port-目标 sort-类型 brand-品牌
*    返 回 值: 总字节长度（0 表示分配失败）
*********************************************************************************************************
*/
int onvif_agreement_create(char *buf, char *onvif_cmd, char *ip, int port, uint8_t sort, uint8_t brand)
{
    if (buf == NULL || onvif_cmd == NULL || ip == NULL) return 0;
    int xml_len = 0;
    int http_len = 0;
    char user_name[30] = IPC_USER_NAME;
    char password[30] = IPC_PASSWORD;
    char cmd[30] = {0};
    char *xml_buf = NULL;
    char *http_buf = NULL;

    snprintf(cmd, sizeof(cmd), "%s", onvif_cmd);
    http_buf = (char *)calloc(1, 320);
    xml_buf = (char *)calloc(1, 1536);
    if (http_buf == NULL || xml_buf == NULL) {
        if (http_buf) free(http_buf);
        if (xml_buf) free(xml_buf);
        return 0;
    }

    xml_len = onvif_xml(xml_buf, user_name, password, cmd, sort, brand);
    if (xml_len > 0) http_len = onvif_http_head(http_buf, ip, port, cmd, xml_len, sort, brand);
    if (xml_len > 0 && http_len > 0) {
        memcpy(buf, http_buf, (size_t)http_len);
        memcpy(buf + http_len, xml_buf, (size_t)xml_len);
    } else {
        http_len = xml_len = 0;
    }

    free(xml_buf);
    free(http_buf);
    return (xml_len + http_len);
}

/*
*********************************************************************************************************
*    函 数 名: onvif_time_str_create
*    功能说明: 生成 SetSystemDateAndTime 的 UTCDateTime XML 片段（使用系统时钟转 UTC）
*    形    参: buff-输出缓冲
*    返 回 值: 字符串长度
*********************************************************************************************************
*/
int onvif_time_str_create(char *buff)
{
    if (buff == NULL) return 0;
    time_t now = time(NULL);
    struct tm tmv;
    if (gmtime_r(&now, &tmv) == NULL) return 0;

    int length = 0;
    length = sprintf(buff, "<DateTimeType>Manual</DateTimeType><DaylightSavings>false</DaylightSavings>");
    length += sprintf(buff + length, "<TimeZone><TZ xmlns=\"http://www.onvif.org/ver10/schema\">CST-8:00:00</TZ></TimeZone>");
    length += sprintf(buff + length, "<UTCDateTime><Time xmlns=\"http://www.onvif.org/ver10/schema\"><Hour>%d</Hour><Minute>%d</Minute><Second>%d</Second></Time>",
                      tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    length += sprintf(buff + length, "<Date xmlns=\"http://www.onvif.org/ver10/schema\"><Year>%d</Year><Month>%d</Month><Day>%d</Day></Date></UTCDateTime></SetSystemDateAndTime>",
                      tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday);
    return length;
}

/*
*********************************************************************************************************
*    函 数 名: onvif_get_set_times
*    功能说明: 读取本机 RTC 当前本地时间到 rtc_time_t
*    形    参: time_t-输出结构指针
*    返 回 值: 无
*********************************************************************************************************
*/
void onvif_get_set_times(rtc_time_t *time_t)
{
    if (time_t == NULL) return;
    RTC_Time rt;
    memset(&rt, 0, sizeof(rt));
    rtc_get_time(&rt);
    time_t->year = (uint16_t)rt.year;
    time_t->month = (uint8_t)rt.month;
    time_t->data = (uint8_t)rt.day;
    time_t->week = (uint8_t)rt.weekday;
    time_t->hour = (uint8_t)rt.hour;
    time_t->min = (uint8_t)rt.minute;
    time_t->sec = (uint8_t)rt.second;
}

/******************************************  (END OF FILE) **********************************************/
