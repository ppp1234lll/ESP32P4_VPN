/*
*********************************************************************************************************
*    模块名称: SNMP UDP 客户端（LWIP/snmp_udp）
*    功能说明: snmp_udp.c（移植自参考工程 snmp_udp.c，实现海康/大华摄像机与交换机的 SNMPv2c GET 查询）
*    形    参: V1.0
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植到 LWIP/snmp_udp：整合原 biz_compat.c 的 snmp_oid_str_to_ber 安全编码、
*                                     g_lwipdev 状态本地化，补齐 snmp_stop_function 与生命周期查询接口，
*                                     修正参考 BER/OID 越界、响应解析越界、栈大小单位及强制 hex 打印问题
*        V1.1    2026-12-28   --       修复 snmp_start_function 未置 sg_snmp_status_t.status = SNMP_START 导致状态机
*                                     落入 default 直接结束、不发任何查询包的缺陷；新增带忙检返回值的 snmp_start_request()
*        V1.2    2026-12-28   --       snmp_delete 临界区改带 portMUX_TYPE 参数的 taskENTER_CRITICAL/taskEXIT_CRITICAL
*                                     （适配 ESP-IDF SMP）
*        V1.3    2026-12-28   --       大华 SNMP 整数解析 sprintf 改 "%lu" + (unsigned long)val，
*                                     修复 uint32_t 与 %u 格式不匹配（-Werror=format）
*********************************************************************************************************
*/
#include "esp_log.h"
#include "snmp_udp.h"
#include "main.h"
#include "lwip/sockets.h"
#include "lwip_state.h"

static const char *TAG = "snmp_udp";

#define SNMP_DEBUG           0

#define SNMP_PRIO            9
#define SNMP_STK_SIZE        6144U          /* ESP-IDF xTaskCreate 栈单位为字节 */

static portMUX_TYPE s_snmp_mux = portMUX_INITIALIZER_UNLOCKED;

uint8_t snmp_send_buff[128] = {0};  // 发送缓存
uint8_t snmp_recv_buff[512] = {0};  // 接收缓存

static int snmp_sock = -1;
static volatile uint8_t s_snmp_udp_status = LWIP_UDP_NO_CONNECT;
static volatile uint8_t s_snmp_reset = 0;
static volatile uint8_t snmp_exit_req = 0;  /* 1: 任务已停到安全点, 待外部同步删除 */

// 配置参数
#define SNMP_PORT             161            // SNMP端口号
#define SNMP_READ_COMMUNITY   "public"       // SNMP社区名（读取）
#define SNMP_WRITE_COMMUNITY  "private"      // SNMP社区名（写入）
#define SNMP_TARGET_IP        "192.168.2.1"  // SNMP目标IP

#define TEST_DAHUA_IPC      "192.168.1.108"
#define TEST_HIK_IPC        "192.168.1.64"
#define TEST_SNMP_IP        "192.168.1.222"

#define MAX_PORT_NUM    10             // 最大端口数（10口）
// 存储SNMP获取的参数
snmp_param_t sg_snmp_param_t;

// SNMP运行状态
typedef struct {
    uint8_t param_times;    // 参数获取次数
    uint8_t circul_times;   // 循环次数
    uint8_t status;         // 运行状态
    char snmp_ipbuf[32];    // SNMP IP地址
    uint8_t snmp_ipc_brand;     // IPC品牌
    uint8_t snmp_dev_type;     // SNMP 设备类型
} snmp_run_t;
snmp_run_t  sg_snmp_status_t;   // 运行状态
snmp_oid_t  *snmp_oid_param; 
// SNMP任务函数
static void snmp_thread(void *arg)
{
    LWIP_UNUSED_ARG(arg);
    int send_len = 0;

    snmp_oid_param = app_get_snmp_oid_function();
    uint32_t recv_times = 0; // 接收计时
    uint32_t recv_start_times = 0;

    while (1) 
    {
        if(s_snmp_udp_status == LWIP_UDP_INIT_CONNECT) // UDP连接初始化
        {
            s_snmp_udp_status = LWIP_UDP_CONNECT;
            if(SNMP_DEBUG)  ESP_LOGI(TAG, "snmp successed...");
        }
        else if(s_snmp_udp_status == LWIP_UDP_CONNECT) // 连接成功
        {    
            switch(sg_snmp_status_t.status)
            {
                case SNMP_START:
                    //1、获取设备类型、IP地址:0-5摄像机  6:光猫  7:交换机
                    switch(app_get_snmp_dev_type_function())
                    {
                        case 0:
                        case 1:
                        case 2:
                        case 3:
                        case 4:
                        case 5:
                            sg_snmp_status_t.snmp_dev_type = SNMP_IPC;
                            if(app_get_camera_param_function(sg_snmp_status_t.snmp_ipbuf, &sg_snmp_status_t.snmp_ipc_brand, app_get_snmp_dev_type_function()) < 0)
                            {
                                sg_snmp_status_t.status = SNMP_END;
                                if(SNMP_DEBUG) ESP_LOGI(TAG, "get camera ip failed");
                            }
                            else {
                                sg_snmp_status_t.status = SNMP_LINK;
                            }
                            break;
                        case 6:
                            sg_snmp_status_t.snmp_dev_type = SNMP_ONV;
                            sprintf(sg_snmp_status_t.snmp_ipbuf,"%d.%d.%d.%d",snmp_oid_param->onv_ip[0],snmp_oid_param->onv_ip[1],snmp_oid_param->onv_ip[2],snmp_oid_param->onv_ip[3]);
                            sg_snmp_status_t.status = SNMP_LINK;
                        break;
                        case 7:
                            sg_snmp_status_t.snmp_dev_type = SNMP_SWITCH;
                            sprintf(sg_snmp_status_t.snmp_ipbuf,"%d.%d.%d.%d",snmp_oid_param->switch_ip[0],snmp_oid_param->switch_ip[1],snmp_oid_param->switch_ip[2],snmp_oid_param->switch_ip[3]);
                            sg_snmp_status_t.status = SNMP_LINK;
                        break;
                        default:
                            sg_snmp_status_t.status = SNMP_END;
                    }
                    break;
                case SNMP_LINK:
                    // 2、连接SNMP服务器
                    if(snmp_link_function(sg_snmp_status_t.snmp_ipbuf,SNMP_PORT) < 0)
                    {
                        sg_snmp_status_t.status = SNMP_END;
                        if(SNMP_DEBUG) ESP_LOGI(TAG, "snmp link failed");
                    }
                    else {
                        sg_snmp_status_t.status = SNMP_SEND;
                    }
                    break;
                case SNMP_SEND:
                    // 3、发送SNMP请求（全部发送后再接收）
                    switch(sg_snmp_status_t.snmp_dev_type)
                    {
                        case SNMP_IPC:
                            for(uint8_t i = 0;i < IPC_OID_MAX;i++)
                            {
                                send_len = snmp_build_get_packet(snmp_send_buff,sizeof(snmp_send_buff),i,sg_snmp_status_t.snmp_dev_type,0);
                                if(send_len > 0)
                                {
                                    snmp_send_function((char*)sg_snmp_status_t.snmp_ipbuf,SNMP_PORT,(char*)snmp_send_buff,send_len);
                                }
                                vTaskDelay(pdMS_TO_TICKS(50));
                            }
                            break;
                        case SNMP_ONV:
                            break;
                        case SNMP_SWITCH:
                            for(uint8_t i = 0;i < SW_OID_MAX;i++)
                            {
                                switch(i)
                                {
                                    case SW_PORT:
                                    case SW_POE:
                                    case SW_POE_POWER:
                                        for(uint8_t port = 1;port <= MAX_PORT_NUM;port++)
                                        {
                                            send_len = snmp_build_get_packet(snmp_send_buff,sizeof(snmp_send_buff),i,sg_snmp_status_t.snmp_dev_type,port);
                                            if(send_len > 0)
                                            {
                                                snmp_send_function((char*)sg_snmp_status_t.snmp_ipbuf,SNMP_PORT,(char*)snmp_send_buff,send_len);
                                            }
                                            vTaskDelay(pdMS_TO_TICKS(50));
                                        }
                                        break;
                                    default:
                                        send_len = snmp_build_get_packet(snmp_send_buff,sizeof(snmp_send_buff),i,sg_snmp_status_t.snmp_dev_type,0);
                                        if(send_len > 0)
                                        {
                                            snmp_send_function((char*)sg_snmp_status_t.snmp_ipbuf,SNMP_PORT,(char*)snmp_send_buff,send_len);
                                        }
                                        vTaskDelay(pdMS_TO_TICKS(50));
                                        break;
                                }
                            }
                            break;
                        default:
                            sg_snmp_status_t.status = SNMP_END;
                            break;
                    }
                    // 设置短超时(200ms), 进入接收阶段
                    {
                        struct timeval timeout;
                        timeout.tv_sec = 0;
                        timeout.tv_usec = 200000;
                        setsockopt(snmp_sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
                    }
                    recv_times = (uint32_t)(esp_timer_get_time() / 1000);
                    recv_start_times = recv_times;
                    sg_snmp_status_t.status = SNMP_RECV;
                break;
                case SNMP_RECV: // 4、接收SNMP响应（空闲500ms结束，最大等待5秒）
                    while (((uint32_t)(esp_timer_get_time() / 1000) - recv_times) <= 500U &&
                           ((uint32_t)(esp_timer_get_time() / 1000) - recv_start_times) <= 5000U)
                    {
                        int recv_ret = snmp_recv_function(0);
                        if (recv_ret > 0)
                        {
                            recv_times = (uint32_t)(esp_timer_get_time() / 1000); // 收到数据则刷新计时
                        }
                        wdt_feed();
                        if (snmp_sock < 0) break;
                    }
                    sg_snmp_status_t.status = SNMP_END;
                break;
                case SNMP_END:
                    if(snmp_sock >= 0)
                    {
                        close(snmp_sock);
                        snmp_sock = -1;
                    }
                    sg_snmp_status_t.status = SNMP_NONE;
                    /* 不自删除, 也不在此复位 snmp_status: 置退出请求并挂起, 由 eth 任务
                     * 调用 snmp_delete() 在其它任务上下文同步删除并复位状态, 立即回收栈/TCB,
                     * 避免自删除延迟回收 + 重建竞态 */
                    snmp_exit_req = 1;
                    for(;;)
                    {
                        vTaskSuspend(NULL);
                    }
                default:
                    break;
            }
        }

        if(s_snmp_reset == 1)
        {
            s_snmp_reset = 0;
            if(snmp_sock >= 0)
            {
                close(snmp_sock);
                snmp_sock = -1;
            }
            sg_snmp_status_t.status = SNMP_NONE;
            snmp_exit_req = 1;
            for(;;)
            {
                vTaskSuspend(NULL);
            }
        }
        wdt_feed();    
        vTaskDelay(pdMS_TO_TICKS(50));              // 延时10ms        
    }
}

TaskHandle_t snmp_task_handle = NULL;

/*
*********************************************************************************************************
*    函 数 名: snmp_task_init
*    功能说明: 初始化SNMP任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
unsigned char snmp_task_init(void)
{
    BaseType_t res;
    if(snmp_exit_req){ return 0; }                  /* 有任务待回收, 本轮先不创建 */
    if(snmp_task_handle != NULL){ return pdPASS; }  /* 已存在, 不重复创建 */

    res = xTaskCreate(  (TaskFunction_t )snmp_thread,
                        (const char *   )"snmp_thread",
                        (uint16_t       )SNMP_STK_SIZE,
                        (void *         )NULL,
                        (UBaseType_t    )SNMP_PRIO,
                        (TaskHandle_t * )&snmp_task_handle);
    if (res != pdPASS)
    {
        ESP_LOGI(TAG, "snmp_thread: xTaskCreate failed");
        snmp_task_handle = NULL;
        s_snmp_udp_status = LWIP_UDP_NO_CONNECT;
    }
    return res;
}

/*
*********************************************************************************************************
*    函 数 名: snmp_start_request
*    功能说明: 请求启动一次 SNMP 查询（带状态机复位与待回收任务检查）
*    形    参: 无
*    返 回 值: 1-已启动 0-任务运行中或上轮任务待 eth 回收（调用方可稍后重试）
*********************************************************************************************************
*/
uint8_t snmp_start_request(void)
{
    if (snmp_exit_req || snmp_task_handle != NULL) return 0;
    s_snmp_reset = 0;
    sg_snmp_status_t.status = SNMP_START;       /* 状态机入口必须为 SNMP_START，否则落 default 直接结束 */
    s_snmp_udp_status = LWIP_UDP_INIT_CONNECT;
    snmp_task_init();
    if(SNMP_DEBUG)  ESP_LOGI(TAG, "snmp_start...");
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: snmp_start_function
*    功能说明: snmp启动函数
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void snmp_start_function(void)
{
    (void)snmp_start_request();
}

/*
*********************************************************************************************************
*    函 数 名: snmp_stop_function
*    功能说明: 请求停止 SNMP 后台任务（安全关闭 socket 后挂起，由 snmp_delete 回收）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void snmp_stop_function(void)
{
    if (snmp_task_handle != NULL) s_snmp_reset = 1;
    else s_snmp_udp_status = LWIP_UDP_NO_CONNECT;
}

uint8_t snmp_udp_get_state(void)
{
    return s_snmp_udp_status;
}

void snmp_udp_set_state(uint8_t state)
{
    s_snmp_udp_status = state;
}

uint8_t snmp_udp_is_running(void)
{
    return (snmp_task_handle != NULL && snmp_exit_req == 0) ? 1U : 0U;
}

void snmp_udp_request_reset(void)
{
    s_snmp_reset = 1;
}

/*
*********************************************************************************************************
*    函 数 名: snmp_delete
*    功能说明: 回收已完成并停到安全点的SNMP任务; 须由 eth 任务等其它任务上下文周期调用,
*              在外部上下文 vTaskDelete 并复位状态, 立即回收栈/TCB, 避免自删除延迟回收
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void snmp_delete(void)
{
    TaskHandle_t h;

    if(snmp_exit_req == 0){ return; }

    taskENTER_CRITICAL(&s_snmp_mux);    /*进入临界区*/
    h = snmp_task_handle;
    snmp_task_handle = NULL;
    snmp_exit_req = 0;
    taskEXIT_CRITICAL(&s_snmp_mux);    /*退出临界区*/

    s_snmp_udp_status = LWIP_UDP_NO_CONNECT;

    if(h != NULL){ vTaskDelete(h); }
}
/*
*********************************************************************************************************
* 函 数 名: snmp_set_enable_flag
* 功    能：设置允许查询SNMP标志位
* 入口参数：flag 标志位
* 返回参数：无
* 说    明：0：不允许   1：允许
*********************************************************************************************************
*/
void snmp_set_enable_flag(uint8_t flag) 
{
    sg_snmp_status_t.status = flag;
}

/*
*********************************************************************************************************
* 函 数 名: snmp_get_status
* 功    能：获取SNMP运行状态
* 入口参数：无
* 返回参数：运行状态
* 说    明：0：未连接   1：运行中
*********************************************************************************************************
*/
uint8_t snmp_get_status(void) 
{
    return sg_snmp_status_t.status;
}

/*
*********************************************************************************************************
*    函 数 名: snmp_link_function
*    功能说明: snmp连接函数
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
int snmp_link_function(char *ip,int port)
{
    struct sockaddr_in local_addr;
    struct timeval tv_out;
    int ret = 0;
    
    if(snmp_sock >= 0)
    {
        close(snmp_sock);
        snmp_sock = -1;
    }

    snmp_sock = socket(AF_INET, SOCK_DGRAM, 0); // SOCK_DGRAM:提供面向连接的稳定传输，即UDP协议 
    if (snmp_sock < 0)
    {
        if(SNMP_DEBUG) ESP_LOGI(TAG, "Socket error");
        close(snmp_sock);
        return -1;  // 失败
    }            
    else
    {
        /* 设置要连接的服务器的地址 */
        local_addr.sin_family = AF_INET;
        local_addr.sin_addr.s_addr = htonl(INADDR_ANY);//inet_addr(ip_param); /*<! 待与 socket 绑定的本地网络接口 IP */   
        local_addr.sin_port = htons(0);     /* 客户端使用临时本地端口，避免绑定对端 161 端口冲突 */ /*<! 待与 socket 绑定的本地端口号 */                  
        ret = bind(snmp_sock, (struct sockaddr*)&local_addr, sizeof(local_addr));        // 将 Socket 与本地某网络接口绑定 
        if(ret != 0 )
        {    
            if(SNMP_DEBUG) ESP_LOGI(TAG, "udp bind error ");
        }
        else
        {
            int rcvbuf = 4096;
            struct timeval snd_tv = { .tv_sec = 2, .tv_usec = 0 };
            tv_out.tv_sec = 1;
            tv_out.tv_usec = 0;
            (void)setsockopt(snmp_sock, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
            (void)setsockopt(snmp_sock, SOL_SOCKET, SO_RCVTIMEO, &tv_out, sizeof(tv_out));
            (void)setsockopt(snmp_sock, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));
            if(SNMP_DEBUG) ESP_LOGI(TAG, "udp bind...success... ");
        }    
        return ret;  
    }
}

/*
*********************************************************************************************************
*    函 数 名: snmp_send_function
*    功能说明: snmp发送函数
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
int8_t snmp_send_function(char* ip,int port,char* data,int len)
{
    struct sockaddr_in remote_addr;
    int ret = 0;
        
    memset((void *)&remote_addr,0,sizeof(struct sockaddr_in));
    remote_addr.sin_family      = AF_INET;  
    remote_addr.sin_port        = htons(port);    // 转换成网络
    remote_addr.sin_addr.s_addr = inet_addr(ip);  // 将一个字符串格式的ip地址转换成一个uint32_t数字格式

    ret = sendto(snmp_sock, data, len, 0, (struct sockaddr *)&remote_addr, sizeof(remote_addr));
    if(ret < 0)
    {
        if(SNMP_DEBUG) ESP_LOGI(TAG, "sendto error ");
    }
    else
    {
        if(SNMP_DEBUG) ESP_LOGI(TAG, "sendto...success... ");
    }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: snmp_build_get_packet
*    功能说明: 构造构造GET请求包（单OID）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
int snmp_build_get_packet(uint8_t *packet, int max_len, uint8_t oid,uint8_t brand_type,uint8_t port_id) 
{
    uint8_t oid_bytes[32];
    int oid_len = 0;
    snmp_oid_t  *oid_ber = app_get_snmp_oid_function();
    if (packet == NULL || oid_ber == NULL || max_len <= 0) return 0;
    if (brand_type == SNMP_IPC && (oid >= IPC_OID_MAX || sg_snmp_status_t.snmp_ipc_brand >= IPC_MAX)) return 0;
    if (brand_type == SNMP_ONV && oid >= ONV_OID_MAX) return 0;
    if (brand_type == SNMP_SWITCH && oid >= SW_OID_MAX) return 0;

    switch(brand_type)
    {
        case SNMP_IPC:
            if(oid_ber->ipc_ber_len[sg_snmp_status_t.snmp_ipc_brand][oid] == 0)
            {
                if(SNMP_DEBUG) ESP_LOGI(TAG, "ipc ber str is null");
                return 0;
            }
            else 
            {
                oid_len = oid_ber->ipc_ber_len[sg_snmp_status_t.snmp_ipc_brand][oid];
                memcpy(oid_bytes, oid_ber->ipc_oid_ber[sg_snmp_status_t.snmp_ipc_brand][oid], oid_len);
            }
        break;

        case SNMP_ONV:
            if(oid_ber->onv_ber_len[0][oid] == 0)
            {
                if(SNMP_DEBUG) ESP_LOGI(TAG, "onv ber str is null");
                return 0;
            }
            else 
            {
                oid_len = oid_ber->onv_ber_len[0][oid];
                memcpy(oid_bytes, oid_ber->onv_oid_ber[0][oid], oid_len);
            }
        break;

        case SNMP_SWITCH:
            switch(oid)
            {
                case SW_PORT:
                case SW_POE:
                case SW_POE_POWER:    
                    if(oid_ber->switch_ber_len[0][oid] == 0)
                    {
                        if(SNMP_DEBUG) ESP_LOGI(TAG, "switch ber str is null");
                        return 0;
                    }
                    else 
                    {
                        oid_len = oid_ber->switch_ber_len[0][oid];
                        memcpy(oid_bytes, oid_ber->switch_oid_ber[0][oid], oid_len);
                        if (oid_len + 1 >= (int)sizeof(oid_bytes)) return 0;
                        oid_bytes[oid_len] = port_id;
                        oid_len++;
                    }
                    break;
                default:
                    if(oid_ber->switch_ber_len[0][oid] == 0)
                    {
                        if(SNMP_DEBUG) ESP_LOGI(TAG, "switch ber str is null");
                        return 0;
                    }
                    else 
                    {
                        oid_len = oid_ber->switch_ber_len[0][oid];
                        memcpy(oid_bytes, oid_ber->switch_oid_ber[0][oid], oid_len);
                    }
                break;
            }
        break;
    }

    int idx = 0;
    if (oid_len <= 0 || oid_len > 48) return 0;
    // 构造Variable Binding（OID+NULL）
    uint8_t vb[64], vb_idx = 0;
    vb[vb_idx++] = 0x30; vb[vb_idx++] = 2 + oid_len + 2;
    vb[vb_idx++] = 0x06; vb[vb_idx++] = oid_len;
    memcpy(&vb[vb_idx], oid_bytes, oid_len); vb_idx += oid_len;
    vb[vb_idx++] = 0x05; vb[vb_idx++] = 0x00;

    // 构造Variable Bindings集合
    uint8_t vbs[70], vbs_idx = 0;
    vbs[vbs_idx++] = 0x30; vbs[vbs_idx++] = vb_idx;
    memcpy(&vbs[vbs_idx], vb, vb_idx); vbs_idx += vb_idx;

    // 构造GET PDU
    uint8_t pdu[80], pdu_idx = 0;
    
    // 生成4字节随机数作为request-id
    uint32_t req_id = (rand() << 16) ^ rand(); // 生成一个随机的32位ID

    pdu[pdu_idx++] = 0xA0; // GetRequest-PDU标签
    pdu[pdu_idx++] = 6 + 3 + 3 + vbs_idx; // request-id现在是6字节(1字节标签+1字节长度+4字节数据)
    
    pdu[pdu_idx++] = 0x02; // Integer
    pdu[pdu_idx++] = 0x04; // 长度为4字节
    pdu[pdu_idx++] = (req_id >> 24) & 0xFF;
    pdu[pdu_idx++] = (req_id >> 16) & 0xFF;
    pdu[pdu_idx++] = (req_id >> 8) & 0xFF;
    pdu[pdu_idx++] = req_id & 0xFF; // request-id
    
    pdu[pdu_idx++] = 0x02; pdu[pdu_idx++] = 0x01; pdu[pdu_idx++] = 0x00; // error-status
    pdu[pdu_idx++] = 0x02; pdu[pdu_idx++] = 0x01; pdu[pdu_idx++] = 0x00; // error-index
    memcpy(&pdu[pdu_idx], vbs, vbs_idx); pdu_idx += vbs_idx;

    // 构造SNMP消息
    packet[idx++] = 0x30;
    packet[idx++] = 3 + 2 + strlen(SNMP_READ_COMMUNITY) + pdu_idx;
    packet[idx++] = 0x02; packet[idx++] = 0x01; packet[idx++] = 0x01; // version
    packet[idx++] = 0x04; packet[idx++] = strlen(SNMP_READ_COMMUNITY);
    memcpy(&packet[idx], SNMP_READ_COMMUNITY, strlen(SNMP_READ_COMMUNITY)); idx += strlen(SNMP_READ_COMMUNITY);
    if ((3 + 2 + (int)strlen(SNMP_READ_COMMUNITY) + pdu_idx) > max_len) return 0;
    memcpy(&packet[idx], pdu, pdu_idx); idx += pdu_idx;

    return idx;
}

/*
*********************************************************************************************************
*    函 数 名: snmp_oid_str_to_ber
*    功能说明: OID字符串转BER编码（SNMP OID标准编码格式）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
static int oid_encode_subid(uint32_t val, uint8_t *out, int cap)
{
    uint8_t tmp[6];
    int n = 0;
    if (out == NULL || cap <= 0) return -1;
    do {
        tmp[n++] = (uint8_t)(val & 0x7FU);
        val >>= 7;
    } while (val > 0 && n < 6);
    if ((n - 1) >= cap) return -1;
    for (int i = n - 1; i >= 0; i--) {
        uint8_t b = tmp[i];
        if (i != 0) b |= 0x80U;
        out[n - 1 - i] = b;
    }
    return n;
}

int snmp_oid_str_to_ber(const char *oid_str, uint8_t *ber, int max_len)
{
    uint32_t oid[32];
    int oid_len = 0;
    if (oid_str == NULL || ber == NULL || max_len <= 0) return 0;

    const char *p = oid_str;
    while (*p != '\0' && oid_len < 32) {
        while (*p == '.') p++;
        if (*p == '\0' || *p < '0' || *p > '9') break;
        uint32_t v = 0;
        while (*p >= '0' && *p <= '9') {
            if (v > 100000000U) return 0;
            v = v * 10U + (uint32_t)(*p - '0');
            p++;
        }
        oid[oid_len++] = v;
    }
    if (oid_len < 2 || oid[0] > 2U || (oid[0] < 2U && oid[1] >= 40U)) return 0;

    int idx = 0;
    int n = oid_encode_subid(40U * oid[0] + oid[1], ber + idx, max_len - idx);
    if (n < 0) return 0;
    idx += n;

    for (int i = 2; i < oid_len; i++) {
        n = oid_encode_subid(oid[i], ber + idx, max_len - idx);
        if (n < 0) return 0;
        idx += n;
    }
    return idx;
}

/*
*********************************************************************************************************
*    函 数 名: snmp_recv_function
*    功能说明: 接收SNMP响应
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
int snmp_recv_function(uint8_t oid)
{
    uint8_t *rcvData = NULL;
    int len = 0;
    struct sockaddr_in recv_addr;
    int sender_len = sizeof(recv_addr);

    memset(snmp_recv_buff,0,sizeof(snmp_recv_buff));
    memset(&recv_addr,0,sizeof(recv_addr));
    rcvData = snmp_recv_buff;

    len = recvfrom(snmp_sock,rcvData,sizeof(snmp_recv_buff),0,(struct sockaddr*)&recv_addr,(socklen_t *)&sender_len);
    (void)oid;
    if(len > 0)
    {
        if (SNMP_DEBUG) {
            char hex[64];
            int off = snprintf(hex, sizeof(hex), "SNMP recv: ");
            for (int i = 0; i < len && i < 16; i++) {
                off += snprintf(hex + off, sizeof(hex) - off, "%02X ", rcvData[i]);
            }
            ESP_LOGD(TAG, "%s", hex);
        }

        switch(sg_snmp_status_t.snmp_dev_type)
        {
            case SNMP_IPC:
                for(uint8_t i = 0;i < IPC_OID_MAX;i++)
                {
                    switch(sg_snmp_status_t.snmp_ipc_brand)
                    {
                        case IPC_HIKVISION:
                            snmp_deal_hikvision_response(rcvData,len,i);
                            break;
                        case IPC_DAHUA:
                            snmp_deal_dahua_response(rcvData,len,i);
                            break;
                        default:
                            break;
                    }                            
                }
                break;
            case SNMP_ONV:
                break;
            case SNMP_SWITCH:
                for(uint8_t i = 0;i < SW_OID_MAX;i++)
                {
                    snmp_deal_switch_response(rcvData,len,i);
                }
                break;
            default:
                break;
        }
    }    
    else
    { 
        len = -1; 
    }
    return len;
}

/*
*********************************************************************************************************
*    函 数 名: snmp_deal_hikvision_response
*    功能说明: 解析并处理海康SNMP设备响应
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
int8_t snmp_deal_hikvision_response(uint8_t *buf, int len,uint8_t oid)
{
    if (len < 2) { return 0; }
    snmp_oid_t  *resp_oid = app_get_snmp_oid_function();
    uint8_t ber_oid[32];
    uint8_t ber_oid_len = 0;

    if(resp_oid->ipc_ber_len[IPC_HIKVISION][oid] == 0)
    {
        if(SNMP_DEBUG) ESP_LOGI(TAG, "ipc oid str is null");
        return 0;
    }
    else 
    {
        ber_oid_len = resp_oid->ipc_ber_len[IPC_HIKVISION][oid];
        memcpy(ber_oid, resp_oid->ipc_oid_ber[IPC_HIKVISION][oid], ber_oid_len);
    }
    
    for (int i = 0; i < len - 2; i++) 
    {
       if (buf[i] == 0x06)  // 找到OID标签（0x06）
        {
            int oid_len = buf[i+1];
            int oid_start = i + 2;

            // 1. 解析设备品牌（OID：.1.3.6.1.4.1.39165.1.6.0）
            if (oid_len == ber_oid_len && memcmp(&buf[oid_start], ber_oid, ber_oid_len) == 0) 
            {
                int val_start = oid_start + oid_len;
                if (oid_start + oid_len + 2 > len || val_start + 2 > len) continue;
                if (buf[val_start] == 0x04) 
                { // 字符串类型
                    int val_len = buf[val_start+1]; if (val_start + 2 + val_len > len) continue;
                    memset(sg_snmp_param_t.ipc_param[IPC_HIKVISION][oid], 0, sizeof(sg_snmp_param_t.ipc_param[IPC_HIKVISION][oid]));
                    int copy_len = (val_len < (int)sizeof(sg_snmp_param_t.ipc_param[IPC_HIKVISION][oid]) - 1) ? val_len : (int)sizeof(sg_snmp_param_t.ipc_param[IPC_HIKVISION][oid]) - 1;
                    memcpy(sg_snmp_param_t.ipc_param[IPC_HIKVISION][oid], &buf[val_start+2], copy_len);
                    if(SNMP_DEBUG) ESP_LOGI(TAG, "Device Model: %s", sg_snmp_param_t.ipc_param[IPC_HIKVISION][oid]);

                    switch(oid)
                    {
                        case IPC_CPU:
                        case IPC_MEM:
                        {
                            // 去除末尾的非数字字符（如 " PERCENT"）
                            char *str = (char *)sg_snmp_param_t.ipc_param[IPC_HIKVISION][oid];
                            for (int k = 0; str[k] != '\0'; k++) {
                                if (str[k] < '0' || str[k] > '9') {
                                    str[k] = '\0';
                                    break;
                                }
                            }
                            break;
                        }
                        default:
                            break;
                    }
                }
            }
        }
    }
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: snmp_deal_dahua_response
*    功能说明: 解析并处理大华视频SNMP设备响应
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
int8_t snmp_deal_dahua_response(uint8_t *buf, int len,uint8_t oid)
{
    if (len < 2) { return 0; }
    snmp_oid_t  *resp_oid = app_get_snmp_oid_function();
    uint8_t ber_oid[32];
    uint8_t ber_oid_len = 0;

    if(resp_oid->ipc_ber_len[IPC_DAHUA][oid] == 0)
    {
        if(SNMP_DEBUG) ESP_LOGI(TAG, "ipc oid str is null");
        return 0;
    }
    else 
    {
        ber_oid_len = resp_oid->ipc_ber_len[IPC_DAHUA][oid];
        memcpy(ber_oid, resp_oid->ipc_oid_ber[IPC_DAHUA][oid], ber_oid_len);
    }

    for (int i = 0; i < len - 2; i++) 
    {
       if (buf[i] == 0x06)  // 找到OID标签（0x06）
        {
            int oid_len = buf[i+1];
            int oid_start = i + 2;

            // 1. 解析设备品牌（OID：.1.3.6.1.4.1.39165.1.6.0）
            if (oid_len == ber_oid_len && memcmp(&buf[oid_start], ber_oid, ber_oid_len) == 0) 
            {
                int val_start = oid_start + oid_len;
                if (oid_start + oid_len + 2 > len || val_start + 2 > len) continue;
                if (buf[val_start] == 0x04) 
                {   // 字符串类型
                    int val_len = buf[val_start+1]; if (val_start + 2 + val_len > len) continue;
                    memset(sg_snmp_param_t.ipc_param[IPC_DAHUA][oid], 0, sizeof(sg_snmp_param_t.ipc_param[IPC_DAHUA][oid]));
                    int copy_len = (val_len < (int)sizeof(sg_snmp_param_t.ipc_param[IPC_DAHUA][oid]) - 1) ? val_len : (int)sizeof(sg_snmp_param_t.ipc_param[IPC_DAHUA][oid]) - 1;
                    memcpy(sg_snmp_param_t.ipc_param[IPC_DAHUA][oid], &buf[val_start+2], copy_len);
                    if(SNMP_DEBUG) ESP_LOGI(TAG, "Device Model: %s", sg_snmp_param_t.ipc_param[IPC_DAHUA][oid]);
                }
                else if (buf[val_start] == 0x02) // integer类型
                {      
                    int val_len = buf[val_start+1]; if (val_start + 2 + val_len > len) continue;
                    memset(sg_snmp_param_t.ipc_param[IPC_DAHUA][oid], 0, sizeof(sg_snmp_param_t.ipc_param[IPC_DAHUA][oid]));
                    
                    // 提取整数值并将其转换为字符串存储
                    if (val_len > 4) continue;
                    uint32_t val = 0;
                    for(int k = 0; k < val_len; k++) {
                        val = (val << 8) | buf[val_start + 2 + k];
                    }
                    sprintf((char *)sg_snmp_param_t.ipc_param[IPC_DAHUA][oid], "%lu", (unsigned long)val);
                    
                    if(SNMP_DEBUG) ESP_LOGI(TAG, "Device Model: %s", sg_snmp_param_t.ipc_param[IPC_DAHUA][oid]);
                }
            }
        }
    }
    return 1;
}

/*
*********************************************************************************************************
*    函 数 名: snmp_deal_switch_response
*    功能说明: 解析并处理交换机SNMP设备响应
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
int8_t snmp_deal_switch_response(uint8_t *buf, int len,uint8_t oid)
{
    if (len < 2) { return 0; }
    snmp_oid_t  *resp_oid = app_get_snmp_oid_function();
    uint8_t ber_oid[32];
    uint8_t ber_oid_len = 0;

    if(resp_oid->switch_ber_len[0][oid] == 0)
    {
        if(SNMP_DEBUG) ESP_LOGI(TAG, "switch oid str is null");
        return 0;
    }
    else 
    {
        ber_oid_len = resp_oid->switch_ber_len[0][oid];
        memcpy(ber_oid, resp_oid->switch_oid_ber[0][oid], ber_oid_len);
    }

    for (int i = 0; i < len - 2; i++) 
    {
       if (buf[i] == 0x06)  // 找到OID标签（0x06）
        {
            int oid_len = buf[i+1];
            int oid_start = i + 2;

            switch(oid)
            {
                case SW_BRAND:
                case SW_MODEL:
                    if (oid_len == ber_oid_len && memcmp(&buf[oid_start], ber_oid, ber_oid_len) == 0) 
                    {
                        int val_start = oid_start + oid_len;
                if (oid_start + oid_len + 2 > len || val_start + 2 > len) continue;
                        if (buf[val_start] == 0x04) 
                        { // 字符串类型
                            int val_len = buf[val_start+1]; if (val_start + 2 + val_len > len) continue;
                            if(oid == SW_BRAND) {
                                memset(sg_snmp_param_t.switch_param[0].brand, 0, sizeof(sg_snmp_param_t.switch_param[0].brand));
                                int copy_len = (val_len < (int)sizeof(sg_snmp_param_t.switch_param[0].brand) - 1) ? val_len : (int)sizeof(sg_snmp_param_t.switch_param[0].brand) - 1;
                                memcpy(sg_snmp_param_t.switch_param[0].brand, &buf[val_start+2], copy_len);        
                            } else if(oid == SW_MODEL) {
                                memset(sg_snmp_param_t.switch_param[0].device_model, 0, sizeof(sg_snmp_param_t.switch_param[0].device_model));
                                int copy_len = (val_len < (int)sizeof(sg_snmp_param_t.switch_param[0].device_model) - 1) ? val_len : (int)sizeof(sg_snmp_param_t.switch_param[0].device_model) - 1;
                                memcpy(sg_snmp_param_t.switch_param[0].device_model, &buf[val_start+2], copy_len);
                                if(SNMP_DEBUG) ESP_LOGI(TAG, "Device Model: %s", sg_snmp_param_t.switch_param[0].device_model);
                            }
                        }
                    }
                    break;
                case SW_PORT:
                case SW_POE:
                case SW_POE_POWER:    
                    for (uint8_t port = 1; port <= MAX_PORT_NUM; port++)
                    {
                        if ((int)ber_oid_len + 1 >= (int)sizeof(ber_oid)) break;
                        ber_oid[ber_oid_len] = port;
                        // 这里不再修改ber_oid_len，只是在当前循环中使用ber_oid_len+1进行比较
                        if (oid_len == ber_oid_len + 1 && memcmp(&buf[oid_start], ber_oid, ber_oid_len + 1) == 0) 
                        {
                            int val_start = oid_start + oid_len;
                if (oid_start + oid_len + 2 > len || val_start + 2 > len) continue;
                            if (buf[val_start] == 0x02) // integer类型
                            {
                                int val_len = buf[val_start+1], val = 0;
                                if (val_len > 4 || val_start + 2 + val_len > len) continue;
                                for (int k = 0; k < val_len; k++) val = (val << 8) | buf[val_start+2+k];
                                if(oid == SW_PORT) {
                                    sg_snmp_param_t.switch_param[0].port_status[port-1] = val;
                                } else if(oid == SW_POE) {
                                    sg_snmp_param_t.switch_param[0].port_poe[port-1] = val;
                                } else if(oid == SW_POE_POWER) {
                                    sg_snmp_param_t.switch_param[0].port_poe_power[port-1] = val;
                                }
                            }
                        }
                    }
                    break;
                default:
                break;
            }
        }
    }
    return 1;
}

/*
*********************************************************************************************************
* 名    称: snmp_get_snmp_param
* 功    能：获取SNMP设备信息
* 入口参数：
* 返回参数：SNMP设备信息
* 说    明： 
*********************************************************************************************************
*/
snmp_param_t *snmp_get_snmp_param(void)
{
    return  &sg_snmp_param_t;
}

/*
*********************************************************************************************************
* 名    称: snmp_get_snmp_ipc_brand
* 功    能：获取SNMP设备品牌
* 入口参数：
* 返回参数：SNMP设备品牌
* 说    明： 
*********************************************************************************************************
*/
uint8_t snmp_get_snmp_ipc_brand(void)    
{
    return  sg_snmp_status_t.snmp_ipc_brand;
}

/******************************************  (END OF FILE) **********************************************/
