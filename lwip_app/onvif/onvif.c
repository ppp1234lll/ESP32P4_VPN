/*
*********************************************************************************************************
*    模块名称: ONVIF / 品牌私有 UDP 摄像机发现模块（LWIP/onvif）
*    功能说明: onvif.c（移植自参考工程 onvif.c，支持海康/大华/宇视/标准 ONVIF 组播与广播发现）
*    形    参: V1.0
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植到 LWIP/onvif：UDP 走 lwIP BSD socket，状态管理内部静态化；
*                                     不挂载 SADP(0x8033) 二层原始帧部分（ESP-IDF esp_netif 无对应 input hook）；
*                                     修复参考 ipc_param 越界先写后判、onvif_save_ipc_info sscanf 写 uint8_t 栈溢出、
*                                     onvif_get_ipc_param_info 多处 NULL 解引用、NET_Detection 10 路越界等问题
*        V1.1    2026-12-28   --       onvif_udp_delete 临界区改带 portMUX_TYPE 参数的
*                                     taskENTER_CRITICAL/taskEXIT_CRITICAL（适配 ESP-IDF SMP）
*        V1.2    2026-12-28   --       HIKVISION_IPC_Search_API 中 uuid 的 onvif_id[0] 强转 unsigned，
*                                     修复 uint32_t 与 %08X 格式不匹配（-Werror=format）
*        V1.3    2026-12-28   --       删除未使用的静态变量 s_udp_onvif_flag，消除 -Wunused-variable 告警
*********************************************************************************************************
*/
#include "main.h"
#include "onvif.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"

#define ONVIF_DEBUG             0

//TCP客户端任务
#define ONVIF_PRIO              9
#define ONVIF_STK_SIZE          8192U   /* ESP-IDF xTaskCreate 栈单位为字节 */
static portMUX_TYPE s_onvif_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t Onvif_Task_Handler = NULL;
static volatile uint8_t s_onvif_udp_status = LWIP_UDP_NO_CONNECT;
static volatile uint8_t s_onvif_udp_reset = 0;
static volatile uint8_t s_onvif_exit_req = 0;  /* 1: 任务已停到安全点, 待外部同步删除 */

char onvif_search_buff[ONVIF_TX_BUFSIZE] = {0};  // 发送缓存
char onvif_recv_buff[ONVIF_RX_BUFSIZE] = {0};  // 接收缓存

#define ONVIF_SEARCH_NUM        3   // ONVIF搜索次数
#define ONVIF_RECV_NUM          10  // ONVIF接收数据包次数
#define ONVIF_IPC_NUM           6   // 摄像机数量
#define ONVIF_SEARCH_TIME       10  // 60S

char dahua_protocol_buf[105] = { /* Packet 23 */
0x20, 0x00, 0x00, 0x00, 0x44, 0x48, 0x49, 0x50,0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x49, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,0x49, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x7b, 0x20, 0x22, 0x6d, 0x65, 0x74, 0x68, 0x6f,0x64, 0x22, 0x20, 0x3a, 0x20, 0x22, 0x44, 0x48, 
0x44, 0x69, 0x73, 0x63, 0x6f, 0x76, 0x65, 0x72,0x2e, 0x73, 0x65, 0x61, 0x72, 0x63, 0x68, 0x22, 
0x2c, 0x20, 0x22, 0x70, 0x61, 0x72, 0x61, 0x6d,0x73, 0x22, 0x20, 0x3a, 0x20, 0x7b, 0x20, 0x22, 
0x6d, 0x61, 0x63, 0x22, 0x20, 0x3a, 0x20, 0x22,0x22, 0x2c, 0x20, 0x22, 0x75, 0x6e, 0x69, 0x22, 
0x20, 0x3a, 0x20, 0x31, 0x20, 0x7d, 0x20, 0x7d,0x0a };

char dahua_protocol_buf1[32] = { /* Packet 23 */
0xa3,0x01,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x02,0x00,0x00,
0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00};

const char onvif_search_data[] = {"<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\" xmlns:a=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\"><s:Header><a:Action s:mustUnderstand=\"1\">http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe</a:Action><a:MessageID>uuid:bf3b6784-eb7b-41cf-b096-f902214bb40d</a:MessageID><a:ReplyTo><a:Address>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</a:Address></a:ReplyTo><a:To s:mustUnderstand=\"1\">urn:schemas-xmlsoap-org:ws:2005:04:discovery</a:To></s:Header><s:Body><Probe xmlns=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\"><d:Types xmlns:d=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" xmlns:dp0=\"http://www.onvif.org/ver10/network/wsdl\">dp0:NetworkVideoTransmitter</d:Types></Probe></s:Body></s:Envelope>"};


uint16_t dahua_port_buf[4] = {  DAHUA_MULTICAST_PROT1,DAHUA_MULTICAST_PROT2,\
                                DAHUA_MULTICAST_PROT3,DAHUA_MULTICAST_PROT4};

static IPC_Info_t ipcInfo;  // IPC摄像头参数

static int onvif_sock = -1;

//udp任务函数
static void onvif_thread(void *arg)
{
    int ret = 0;
    struct ip_mreq mreq_onvif,mreq_dahua;             // 多播地址结构体
    struct local_ip_t  *local = app_get_local_network_function();
    char ip_param[20] = {0};
    
    LWIP_UNUSED_ARG(arg);
    
    if(ONVIF_DEBUG) printf("create onvif \r\n");
    
    while (1) 
    {
        if(s_onvif_udp_status == LWIP_UDP_INIT_CONNECT) // UDP连接中
        {                
            snprintf(ip_param,sizeof(ip_param),"%d.%d.%d.%d",local->ip[0],local->ip[1],local->ip[2],local->ip[3]);
            onvif_sock = socket(AF_INET, SOCK_DGRAM, 0);  // 创建socket
            if(onvif_sock < 0) 
            {
                if(ONVIF_DEBUG) printf("sock error \r\n");
                s_onvif_udp_reset = 1;
            }    
            else
            {
                // local_addr.sin_family = AF_INET;
                // local_addr.sin_addr.s_addr = htonl(INADDR_ANY);//inet_addr(ip_param); /*<! 待与 socket 绑定的本地网络接口 IP */   
                // local_addr.sin_port = htons(LOCAL_MULTICAST_PROT); /*<! 待与 socket 绑定的本地端口号 */                  
                // ret = bind(sockfd, (struct sockaddr*)&local_addr, sizeof(local_addr));        // 将 Socket 与本地某网络接口绑定 
                // if(ret != 0 )
                // {    
                //     if(ONVIF_DEBUG) printf("bind error \r\n");
                // }
                // else
                {
                    // if(ONVIF_DEBUG) printf("onvif bind success\r\n");
                    
                    // 加入海康、ONVIF组播地址
                    mreq_onvif.imr_multiaddr.s_addr=inet_addr(MULTICAST_ADDR); /*<! 多播组 IP 地址设置 */
                    mreq_onvif.imr_interface.s_addr = htonl(INADDR_ANY);//inet_addr(ip_param); /*<! 待加入多播组的 IP 地址 */   
                    // 添加多播组成员（该语句之前，socket 只与 某单播IP地址相关联 执行该语句后 将与多播地址相关联）
                    ret = setsockopt(onvif_sock,IPPROTO_IP,IP_ADD_MEMBERSHIP,&mreq_onvif,sizeof(mreq_onvif));
                    if(ret != 0 )
                    {    
                        if(ONVIF_DEBUG) printf("MULTICAST_ADDR error:%d\r\n",ret);
                    }                    
                    // 加入大华组播地址
                    mreq_dahua.imr_multiaddr.s_addr=inet_addr(DAHUA_MULTICAST_ADDR1); /*<! 多播组 IP 地址设置 */
                    mreq_dahua.imr_interface.s_addr = htonl(INADDR_ANY);//inet_addr(ip_param); /*<! 待加入多播组的 IP 地址 */   
                    ret = setsockopt(onvif_sock,IPPROTO_IP,IP_ADD_MEMBERSHIP,&mreq_dahua,sizeof(mreq_dahua));
                    if(ret != 0 )
                    {    
                        if(ONVIF_DEBUG) printf("DAHUA_MULTICAST_ADDR error:%d\r\n",ret);
                    }                
                        
//                    tv_out.tv_sec = 10;
//                    tv_out.tv_usec = 0;
//                    setsockopt(onvif_sock, SOL_SOCKET, SO_RCVTIMEO, &tv_out, sizeof(tv_out));            //recv延时时间设置

//                    int value = 1; //1 开启端口复用 0关闭
//                    setsockopt(onvif_sock, SOL_SOCKET, SO_BROADCAST, &value, sizeof(value));
                    
                    int value = 1; //1 开启端口复用 0关闭
                    setsockopt(onvif_sock, SOL_SOCKET, SO_BROADCAST, &value, sizeof(value));

                    int flags = fcntl(onvif_sock, F_GETFL, 0);
                    (void)fcntl(onvif_sock, F_SETFL, flags | O_NONBLOCK);   /* 设置为非阻塞模式 */
                    
                    s_onvif_udp_status = LWIP_UDP_CONNECT;
                    ipcInfo.onvif_times = app_get_onvif_time();;
                    ipcInfo.search_flag |= ONVIF_INIT|ONVIF_START;
                    if(ONVIF_DEBUG)  printf("onvif successed...\n");
                }
            }
        }
        else if(s_onvif_udp_status == LWIP_UDP_CONNECT) // 连接成功
        {        
            if((ipcInfo.search_flag & ONVIF_INIT)== ONVIF_INIT )  // 初始化参数
            {
                if(ONVIF_DEBUG)  printf("onvif_init...\n");
                ipcInfo.search_flag &=~ONVIF_INIT;
                ipcInfo.ipc_protocol_status =  HIKVISION_P;//ONVIF_P;//HIKVISION_P;   //先使用海康协议搜索
                ipcInfo.ipc_num = 0;        
                memset(ipcInfo.ipc_param,0,sizeof(ipcInfo.ipc_param));
                /* L2 SADP(0x8033) 需原始以太网帧输入钩子，ESP-IDF esp_netif 路径不挂载 */
            }
            if((ipcInfo.search_flag & ONVIF_START)== ONVIF_START )  // 开始检测
            {
                ONVIF_Search_API(onvif_sock);
            }
            else if((ipcInfo.search_flag & ONVIF_END)== ONVIF_END ) // 检测结束
            {
                ipcInfo.search_flag &=~ONVIF_END;
                if(ONVIF_DEBUG)  printf("onvif_search_end...\n");
                // ONVIF_IPC_NET_Detection_API();  // 判断网络
            }
        }            
        if(s_onvif_udp_reset == 1)                      // 重启tcp连接
        {
            if(ONVIF_DEBUG) printf("onvif_CLOSE \r\n");
            s_onvif_udp_reset = 0;
            ipcInfo.onvif_times = 0;
            if (onvif_sock >= 0) { close(onvif_sock); onvif_sock = -1; }
            s_onvif_udp_status = LWIP_UDP_NO_CONNECT;
            /* 不自删除: 置退出请求并挂起, 由 eth 任务 onvif_udp_delete() 同步删除并复位状态 */
            s_onvif_exit_req = 1;
            for(;;)
            {
                vTaskSuspend(NULL);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));  //延时5s
    }
}
/*
*********************************************************************************************************
*    函 数 名: ONVIF_Search_API
*    功能说明: 发送探测消息
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int ONVIF_Search_API(int sockfd)
{
    int ret=0;

    if(s_onvif_udp_reset){ return 0; }   /* 已请求复位, 立即退出让线程尽快回收 */

    switch(ipcInfo.ipc_protocol_status)
    {
        case HIKVISION_P:
            if(ONVIF_DEBUG) printf("HIKVISION_P_start...\n");
            ret = ONVIF_IPC_Bind_API(sockfd,HIKVISION_MULTICAST_PROT); // 连接端口
            if(ret ==0)
            {
                /* UDP 37020 搜索 */
                for(uint8_t j=0;j<ONVIF_SEARCH_NUM;j++)   // UDP 循环搜索
                {
                    if(s_onvif_udp_reset){ break; }   /* 复位请求, 中止搜索 */
                    HIKVISION_IPC_Search_API(sockfd,MULTICAST_ADDR,HIKVISION_MULTICAST_PROT);
                    vTaskDelay(pdMS_TO_TICKS(100)); // unclexu add
                    for(uint8_t i = 0 ; i < ONVIF_RECV_NUM; i++)
                    { 
                        ONVIF_IPC_Recv_API(sockfd,HIKVISION_P); 
                        vTaskDelay(pdMS_TO_TICKS(10));  //延时5s    
                    }
                }
            }
            ipcInfo.ipc_protocol_status = DAHUA_P;
            // if(sockfd >= 0) 
            //     close(sockfd);
            break;
        
        case DAHUA_P:
            if(ONVIF_DEBUG) printf("DAHUA_P_start...\n");

            for(uint8_t k = 0 ; k < 4; k++)
            {
                if(s_onvif_udp_reset){ break; }   /* 复位请求, 中止搜索 */
                ret = ONVIF_IPC_Bind_API(sockfd,dahua_port_buf[k]); // 连接端口
                if(ret ==0)
                {        
                    for(uint8_t j=0;j<ONVIF_SEARCH_NUM;j++)   // 循环搜索，
                    {
                        if(s_onvif_udp_reset){ break; }   /* 复位请求, 中止搜索 */
                        if(dahua_port_buf[k] == DAHUA_MULTICAST_PROT1)
                        { 
                            DAHUA_IPC_Search_API(sockfd,DAHUA_MULTICAST_ADDR2,dahua_port_buf[k]); 
                        }
                        else
                        { 
                            DAHUA_IPC_Search_API(sockfd,DAHUA_MULTICAST_ADDR1,dahua_port_buf[k]); 
                        }
                        vTaskDelay(pdMS_TO_TICKS(100)); // unclexu add
                        for(uint8_t i = 0 ; i < ONVIF_RECV_NUM; i++)
                        { 
                            
                            ONVIF_IPC_Recv_API(sockfd,DAHUA_P); 
                            vTaskDelay(pdMS_TO_TICKS(10));  //延时5s
                        }
                        
                    }            
                }
                // if(sockfd >= 0) 
                //     close(sockfd);
            }                
            ipcInfo.ipc_protocol_status = UNW_P;    
            break;

        case UNW_P:
            if(ONVIF_DEBUG) printf("UNW_P_start...\n");    
            ret = ONVIF_IPC_Bind_API(sockfd,UNW_MULTICAST_PROT); // 连接端口
            if(ret ==0)
            {        
                for(uint8_t j=0;j<ONVIF_SEARCH_NUM;j++)   // 循环搜索，
                {
                    if(s_onvif_udp_reset){ break; }   /* 复位请求, 中止搜索 */
                    ONVIF_IPC_Search_API(sockfd,UNW_MULTICAST_ADDR,UNW_MULTICAST_PROT);
                    vTaskDelay(pdMS_TO_TICKS(100)); // unclexu add
                    for(uint8_t i = 0 ; i < ONVIF_RECV_NUM; i++)
                    { 
                        ONVIF_IPC_Recv_API(sockfd,UNW_P); 
                        vTaskDelay(pdMS_TO_TICKS(10));  //延时5s
                    }
                    
                }
            }                
            // if(sockfd >= 0) 
            //     close(sockfd);
            ipcInfo.ipc_protocol_status = ONVIF_P;    
            break;
            
        case ONVIF_P:
            if(ONVIF_DEBUG) printf("ONVIF_P_start...\n");
            ret = ONVIF_IPC_Bind_API(sockfd,MULTICAST_PROT); // 连接端口
            if(ret ==0)
            {    
                for(uint8_t j=0;j<ONVIF_SEARCH_NUM;j++)   // 循环搜索，
                {
                    if(s_onvif_udp_reset){ break; }   /* 复位请求, 中止搜索 */
                    ONVIF_IPC_Search_API(sockfd,MULTICAST_ADDR,MULTICAST_PROT);
                    vTaskDelay(pdMS_TO_TICKS(100)); // unclexu add
                    for(uint8_t i = 0 ; i < ONVIF_RECV_NUM; i++)
                    { 
                        ONVIF_IPC_Recv_API(sockfd,ONVIF_P); 
                        vTaskDelay(pdMS_TO_TICKS(10));  //延时5s
                    }
                    
                }
            }
            // if(sockfd >= 0) 
            //     close(sockfd);
            ipcInfo.ipc_protocol_status = IPC_PROTOCOL_END;
            break;

        default: 
            if(sockfd >= 0) 
                close(sockfd);
            ipcInfo.search_flag &=~ONVIF_START;
            ipcInfo.search_flag |= ONVIF_END;  // 搜索结束
            if(ONVIF_DEBUG) printf("ipc_num...%d..\n",ipcInfo.ipc_num);
            break;
    }
    return 0;
}

/*
*********************************************************************************************************
*    函 数 名: ONVIF_IPC_Bind_API
*    功能说明: 发送探测消息
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int ONVIF_IPC_Bind_API(int sockfd,int port)
{
    int ret = 0;
    int opts = 1;
    struct sockaddr_in local_addr;

    memset(&local_addr, 0, sizeof(local_addr));
    setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &opts, sizeof(opts));
    local_addr.sin_family = AF_INET;
    local_addr.sin_addr.s_addr = htonl(INADDR_ANY);//inet_addr(ip_param); /*<! 待与 socket 绑定的本地网络接口 IP */   
    local_addr.sin_port = htons(port); /*<! 待与 socket 绑定的本地端口号 */                  
    ret = bind(sockfd, (struct sockaddr*)&local_addr, sizeof(local_addr));        // 将 Socket 与本地某网络接口绑定 
//    if(ret != 0 )
//    {    
//        printf("bind error \r\n");
//    }
//    else
//    {
//        printf("onvif bind success\r\n");
//    }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: ONVIF_IPC_Send_API
*    功能说明: 发送探测消息
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int ONVIF_IPC_Send_API(int sockfd,char* data,int len,char* ip,int port)
{
    int ret = 0;
    struct sockaddr_in addr;      // internet环境下套接字的地址形式
    
    memset((void *)&addr,0,sizeof(struct sockaddr_in));
    addr.sin_family      = AF_INET;  
    addr.sin_port        = htons(port);    // 转换成网络
    addr.sin_addr.s_addr = inet_addr(ip);  // 将一个字符串格式的ip地址转换成一个uint32_t数字格式

    ret = sendto(sockfd,data,len,0,(struct sockaddr*)&addr,sizeof(addr)); // sendto主要在UDP连接中使用，作用是向另一端发送UDP报文   
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: ONVIF_IPC_Search_API
*    功能说明: 发送ONVIF探测消息
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
/* 探测消息(Probe)，这些内容是ONVIF Device Test Tool 15.06工具搜索IPC时的Probe消息，通过Wireshark抓包工具抓包到的 */
int ONVIF_IPC_Search_API(int sockfd,char* ip,int port)
{
//    uint16_t   Flagrand[9]= { 0 };
//    char uuid_string[50]= { 0 };
    int ret = 0;
    int length = 0;
//    uint32_t onvif_id[3] = {0};
//    char *searchstr;
    
//    start_get_device_id(onvif_id);          // 获取芯片MAC地址
//    // searchstr = (char *)mymalloc(SRAMIN,ONVIF_TX_BUFSIZE);  // 申请内存
//    memset(onvif_search_buff,0,ONVIF_TX_BUFSIZE);
//    searchstr = onvif_search_buff;
//        
//    // 生成uuid,为了保证每次搜索的时候MessageID都是不相同的！因为简单，直接取了随机值
//    Flagrand[0] = rand()%9000 + 1000; //保证四位整数 
//    Flagrand[1] = rand()%9000 + 1000; //保证四位整数
//    Flagrand[2] = rand()%9000 + 1000; //保证四位整数
//    Flagrand[3] = rand()%9000 + 1000; //保证四位整数    
//    Flagrand[4] = rand()%9000 + 1000; //保证四位整数        
//    
//    Flagrand[5] = (uint16_t)(onvif_id[1]);
//    Flagrand[6] = (uint16_t)(onvif_id[1]>>16);
//    Flagrand[7] = (uint16_t)(onvif_id[2]);
//    Flagrand[8] = (uint16_t)(onvif_id[2]>>16);        

//    // 16445-6-d68a-1dd2-11b2-a105-010203040506
//    sprintf(uuid_string,"%04X%01X-%01X-%04X-%04X-%04X-%04X-%04X%04X%04X",
//        Flagrand[0],Flagrand[1]&0x000F,(Flagrand[1]&0x00F0)>>8,Flagrand[2],Flagrand[3],Flagrand[4],
//        Flagrand[5],Flagrand[6],Flagrand[7],Flagrand[8]);  
//    
//    sprintf(uuid_string,"16445-6-d68a-1dd2-11b2-a105-010203040506");
//    
//    length  = sprintf(searchstr,"%s",           "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
//    length += sprintf(searchstr+length,"%s",    "<SOAP-ENV:Envelope xmlns:SOAP-ENV=\"http://www.w3.org/2003/05/soap-envelope\" ");
//    length += sprintf(searchstr+length,"%s",    "xmlns:SOAP-ENC=\"http://www.w3.org/2003/05/soap-encoding\" ");
//    length += sprintf(searchstr+length,"%s",    "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" ");
//    length += sprintf(searchstr+length,"%s",    "xmlns:xsd=\"http://www.w3.org/2001/XMLSchema\" ");
//    length += sprintf(searchstr+length,"%s",    "xmlns:xop=\"http://www.w3.org/2004/08/xop/include\" ");
//    length += sprintf(searchstr+length,"%s",    "xmlns:wsa=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\" ");
//    length += sprintf(searchstr+length,"%s",    "xmlns:tns=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\" ");
//    length += sprintf(searchstr+length,"%s",    "xmlns:dn=\"http://www.onvif.org/ver10/network/wsdl\" ");
//    length += sprintf(searchstr+length,"%s",    "xmlns:wsa5=\"http://www.w3.org/2005/08/addressing\">");
//    length += sprintf(searchstr+length,"%s%s%s","<SOAP-ENV:Header><wsa:MessageID>urn:uuid:",uuid_string,"</wsa:MessageID>");
//    length += sprintf(searchstr+length,"%s",    "<wsa:To SOAP-ENV:mustUnderstand=\"true\">urn:schemas-xmlsoap-org:ws:2005:04:discovery</wsa:To>");
//    length += sprintf(searchstr+length,"%s",    "<wsa:Action SOAP-ENV:mustUnderstand=\"true\">http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe</wsa:Action>");
//    length += sprintf(searchstr+length,"%s",    "</SOAP-ENV:Header><SOAP-ENV:Body><tns:UniviewProbe><tns:Types>dn:NetworkVideoTransmitter</tns:Types>");
//    length += sprintf(searchstr+length,"%s",    "</tns:UniviewProbe></SOAP-ENV:Body></SOAP-ENV:Envelope>");
//    searchstr[length] = 0;

    length  = strlen(onvif_search_data);
    ret = ONVIF_IPC_Send_API(sockfd,(char*)onvif_search_data,length,ip,port);
    
    // printf("onvif_start:%s\n",onvif_search_data);
    
    // myfree(SRAMIN,searchstr);   // 释放内存
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: HIKVISION_IPC_Search_API
*    功能说明: 发送海康摄像机探测消息
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
/* 探测消息(Probe)，这些内容是ONVIF Device Test Tool 15.06工具搜索IPC时的Probe消息，通过Wireshark抓包工具抓包到的 */
int HIKVISION_IPC_Search_API(int sockfd,char* ip,int port)
{
    uint16_t   Flagrand[6];
    char uuid_string[40]= { 0 };
    int ret = 0;
    int length = 0;
    uint32_t onvif_id[3] = {0};
    char *searchstr;
    
    start_get_device_id_hex(onvif_id);          // 获取芯片MAC地址
    // searchstr = (char *)mymalloc(SRAMIN,ONVIF_TX_BUFSIZE);  // 申请内存
    memset(onvif_search_buff,0,ONVIF_TX_BUFSIZE);
    searchstr = onvif_search_buff;

    Flagrand[0] = (uint16_t)(onvif_id[1]>>16);
    Flagrand[1] = (uint16_t)(onvif_id[1]);
    Flagrand[2] = (uint16_t)(onvif_id[2]>>16);        
    
    // 生成uuid,为了保证每次搜索的时候MessageID都是不相同的！因为简单，直接取了随机值
    Flagrand[3] = rand()%9000 + 1000; //保证四位整数 
    Flagrand[4] = rand()%9000 + 1000; //保证四位整数
    Flagrand[5] = rand()%9000 + 1000; //保证四位整数
    
    sprintf(uuid_string,"%08X-%04X-%04X-%04X-%04X%04X%04X",(unsigned)onvif_id[0],
                    Flagrand[0],Flagrand[1],Flagrand[2],Flagrand[3],Flagrand[4],Flagrand[5]);  

    length  = sprintf(searchstr,"%s",           "<?xml version=\"1.0\" encoding=\"utf-8\"?>");    
    length += sprintf(searchstr+length,"%s",    "<Probe><Uuid>");
    length += sprintf(searchstr+length,"%s",    uuid_string);
    length += sprintf(searchstr+length,"%s",    "</Uuid><Types>inquiry</Types></Probe>");
    searchstr[length] = 0;

    // printf("%s\r\n",searchstr);

    ret = ONVIF_IPC_Send_API(sockfd,(char*)searchstr,length,ip,port);
    
    // myfree(SRAMIN,searchstr);   // 释放内存
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: DAHUA_IPC_Search_API
*    功能说明: 发送大华摄像机探测消息
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
/* 探测消息(Probe)，这些内容是ONVIF Device Test Tool 15.06工具搜索IPC时的Probe消息，通过Wireshark抓包工具抓包到的 */
int DAHUA_IPC_Search_API(int sockfd,char* ip,int port)
{
    int ret = 0;
    if(port == DAHUA_MULTICAST_PROT1)
    { 
        ret = ONVIF_IPC_Send_API(sockfd,dahua_protocol_buf1,sizeof(dahua_protocol_buf1),ip,port); 
    }
    else
    { 
        ret = ONVIF_IPC_Send_API(sockfd,dahua_protocol_buf,sizeof(dahua_protocol_buf),ip,port); 
    }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: ONVIF_IPC_Recv_API
*    功能说明: 处理接收数据
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int ONVIF_IPC_Recv_API(int sockfd,uint8_t cmd)
{
    //char rcvData[ONVIF_RX_BUFSIZE]={0}; // unclexu, 局部数组太大，触发系统重启。改为动态申请内存
    char *rcvData = NULL;
    int len=0;
    struct sockaddr_in recv_addr;
    int sender_len=sizeof(recv_addr);
    int temp[6] = {0};
    uint8_t ip[4] = {0};
    uint8_t mac[6] = {0};
    char model[32] = {0};
    uint8_t brand = HIKVISION;
    char ret=0;
    ////

    // rcvData = (char *)mymalloc(SRAMIN, ONVIF_RX_BUFSIZE);
    memset(onvif_recv_buff,0,ONVIF_RX_BUFSIZE);
    rcvData = onvif_recv_buff;

    len = recvfrom(sockfd, rcvData, ONVIF_RX_BUFSIZE - 1, 0, (struct sockaddr*)&recv_addr, (socklen_t *)&sender_len);
    if(len > 0)
    {
        rcvData[len] = 0;
        // printf("%d:%s\r\n",len,rcvData);
        (void)temp;
        uint32_t src_ip = ntohl(recv_addr.sin_addr.s_addr);
        ip[0] = (uint8_t)(src_ip >> 24);
        ip[1] = (uint8_t)((src_ip >> 16) & 0xFFU);
        ip[2] = (uint8_t)((src_ip >> 8) & 0xFFU);
        ip[3] = (uint8_t)(src_ip & 0xFFU);

        onvif_get_ipc_param_info(rcvData,mac,model,&brand,cmd);

        ret = onvif_match_camera_ip(ip);
        if (ret == 0 && ipcInfo.ipc_num < IPC_NUM_MAX)
        {
            uint8_t slot = ipcInfo.ipc_num;
            memcpy(ipcInfo.ipc_param[slot].ip, ip, 4);
            memcpy(ipcInfo.ipc_param[slot].mac, mac, 6);
            snprintf(ipcInfo.ipc_param[slot].model, sizeof(ipcInfo.ipc_param[slot].model), "%s", model);
            ipcInfo.ipc_param[slot].brand = brand;
            ipcInfo.ipc_num++;
        }            
    }    
    else{ len = -1; }

    // myfree(SRAMIN, (void *)rcvData);

    return len;
}

/* 解析 xx:xx:xx:xx:xx:xx 或 xx-xx-xx-xx-xx-xx 格式的 MAC */
static bool onvif_parse_mac_sep(const char *str, uint8_t mac[6])
{
    unsigned int t[6] = {0};
    if (str == NULL || mac == NULL) return false;
    int n = sscanf(str, "%x:%x:%x:%x:%x:%x", &t[0], &t[1], &t[2], &t[3], &t[4], &t[5]);
    if (n != 6) {
        n = sscanf(str, "%x-%x-%x-%x-%x-%x", &t[0], &t[1], &t[2], &t[3], &t[4], &t[5]);
    }
    if (n != 6) return false;
    for (int i = 0; i < 6; i++) {
        if (t[i] > 0xFFU) return false;
        mac[i] = (uint8_t)t[i];
    }
    return true;
}

static void onvif_parse_model_device_type(const char *model_data, char *model)
{
    if (model_data == NULL || model == NULL) return;
    (void)sscanf(model_data, "DeviceType\":\"%31[^\"]\"", model);
}

void onvif_get_ipc_param_info(char *buff, uint8_t *mac, char *model, uint8_t *brand, uint8_t cmd)
{
    LWIP_UNUSED_ARG(cmd);
    if (buff == NULL || mac == NULL || model == NULL || brand == NULL) return;

    char *mac_data = NULL;
    char *model_data = NULL;

    /* 大华 DHIP 二进制包跳过 32 字节头部 */
    if ((uint8_t)buff[0] == 0x20 && buff[4] == 'D' && buff[5] == 'H' && buff[6] == 'I' && buff[7] == 'P') {
        buff += 32;
    }

    if (strstr(buff, "<MAC>") != NULL) {
        *brand = HIKVISION;
        mac_data = strstr(buff, "<MAC>") + 5;
        if (!onvif_parse_mac_sep(mac_data, mac) && ONVIF_DEBUG) printf("hikvision mac parse err\n");
        model_data = strstr(buff, "<DeviceDescription>");
        if (model_data != NULL) {
            (void)sscanf(model_data, "<DeviceDescription>%31[^<]</DeviceDescription>", model);
        }
    } else if (strstr(buff, "mac") != NULL) {
        *brand = DAHUA;
        mac_data = strstr(buff, "\"mac\":\"") + 6;
        if (strstr(buff, "\"mac\":\"") == NULL) mac_data = NULL;
        if (mac_data != NULL) onvif_parse_mac_sep(mac_data, mac);
        onvif_parse_model_device_type(strstr(buff, "DeviceType"), model);
    } else if (strstr(buff, "/macaddr/") != NULL) {
        *brand = UNW;
        unsigned int t[6] = {0};
        mac_data = strstr(buff, "/macaddr/");
        if (mac_data != NULL && sscanf(mac_data, "/macaddr/%x%x%x%x%x%x",
                                      &t[0], &t[1], &t[2], &t[3], &t[4], &t[5]) == 6) {
            for (int i = 0; i < 6; i++) mac[i] = (uint8_t)t[i];
        }
        onvif_parse_model_device_type(strstr(buff, "DeviceType"), model);
    } else if (strstr(buff, "/MAC/") != NULL) {
        mac_data = strstr(buff, "/MAC/") + 5;
        onvif_parse_mac_sep(mac_data, mac);
        model_data = strstr(mac_data, "hardware");
        if (model_data != NULL) {
            if (sscanf(model_data, "hardware/%31[^ ]", model) != 1) {
                (void)sscanf(model_data, "hardware\":\"%31[^\"]\"", model);
            }
            if (strstr(model_data, "HIKVISION") != NULL) *brand = HIKVISION;
        }
    } else if (strstr(buff, "hardware") != NULL) {
        model_data = strstr(buff, "hardware");
        if (model_data != NULL) {
            if (sscanf(model_data, "hardware/%31[^ ]", model) != 1) {
                (void)sscanf(model_data, "hardware\":\"%31[^\"]\"", model);
            }
            if (strstr(model_data, "HIKVISION") != NULL) *brand = HIKVISION;
        }
    } else if (strlen(buff) > 140) {
        mac_data = buff + 120;
        unsigned int t[6] = {0};
        if (sscanf(mac_data, "%x:%x:%x:%x:%x:%x", &t[0], &t[1], &t[2], &t[3], &t[4], &t[5]) == 6) {
            for (int i = 0; i < 6; i++) mac[i] = (uint8_t)t[i];
            *brand = DAHUA;
            char *model_start = mac_data + 17;
            char *name_ptr = strstr(model_start, "Name:");
            if (name_ptr != NULL) {
                size_t mlen = (size_t)(name_ptr - model_start);
                if (mlen > 31) mlen = 31;
                memcpy(model, model_start, mlen);
                model[mlen] = '\0';
            }
        }
    }
}

/*
*********************************************************************************************************
*    函 数 名: onvif_get_ipc_model_info
*    功能说明: 获取摄像机型号
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void onvif_get_ipc_model_info(char *buff,char *string,uint8_t cmd)  
{
    char *model_data;
    char ret=0;
//    printf("buff = %s\n",buff);

    if(strstr(buff,"<DeviceDescription>") != NULL)
    {
        model_data = strstr(buff,"<DeviceDescription>"); // 查找字符串
        ret = sscanf(model_data,"<DeviceDescription>%31[^<]</DeviceDescription>",string);
        
        if(ret != 1)
        {
            if(ONVIF_DEBUG) printf("onvif model error\r\n");
        }
    }
    else    if(strstr(buff,"DeviceType") != NULL)
    {
        model_data = strstr(buff,"DeviceType"); // 查找字符串
        if(model_data != NULL)
        {
            ret = sscanf(model_data,"DeviceType\":\"%31[^\"]\"",string);
        
            if(ret != 1)
            {
                if(ONVIF_DEBUG) printf("onvif model error\r\n");    
            }            
        }
    }    
    else    if(strstr(buff,"/DeviceType/") != NULL)
    {
        model_data = strstr(buff,"/DeviceType/"); // 查找字符串
        if(model_data != NULL)
        {
            ret = sscanf(model_data,"/DeviceType/%31s",string);
            
            if(ret != 1)
            {
                if(ONVIF_DEBUG) printf("onvif model error\r\n");
            }
        }
    }
    else     
        if(ONVIF_DEBUG) printf("onvif model error\r\n");    
    
}

/*
*********************************************************************************************************
*    函 数 名: onvif_get_ipc_brand_info
*    功能说明: 获取摄像机品牌
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void onvif_get_ipc_brand_info(char *buff,uint8_t *brand,uint8_t cmd)  
{

    switch(cmd)
    {
        case HIKVISION_P:    
            *brand = HIKVISION;
        break;
            
        case DAHUA_P:    
            *brand = DAHUA;
        break;    
    
        case UNW_P:    
            *brand = UNW;
        break;    

        case ONVIF_P:    
            *brand = 4;
        break;    
            
        default:    
        break;    
    }        
}

/*
*********************************************************************************************************
*    函 数 名: ONVIF_IPC_NET_Detection_API
*    功能说明: 将新发现的摄像机补充到空闲摄像机槽位（最多 6 路），并刷新已配置摄像机在线状态
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void ONVIF_IPC_NET_Detection_API(void)
{
    uint8_t ip[4] = {0};
    uint8_t cmac[6] = {0};
    bool changed = false;

    /* 1. 仅填充当前为空的槽位（不覆盖用户已配置的 IP） */
    for (uint8_t j = 0; j < ipcInfo.ipc_num && j < IPC_NUM_MAX; j++) {
        uint8_t free_slot = LWIP_ETH_MAX_CAMERAS;
        for (uint8_t i = 0; i < LWIP_ETH_MAX_CAMERAS; i++) {
            app_get_camera_function(ip, i);
            if (onvif_match_ip(ipcInfo.ipc_param[j].ip, ip) < 0) {
                free_slot = LWIP_ETH_MAX_CAMERAS;   /* 该发现 IP 已存在配置中 */
                break;
            }
            if (ip[0] == 0 && ip[1] == 0 && ip[2] == 0 && ip[3] == 0 && free_slot == LWIP_ETH_MAX_CAMERAS) {
                free_slot = i;                      /* 记录第一个空闲槽位 */
            }
        }
        if (free_slot < LWIP_ETH_MAX_CAMERAS) {
            app_set_camera_num_function(ipcInfo.ipc_param[j].ip, free_slot);
            app_set_camera_mac_function(ipcInfo.ipc_param[j].mac, free_slot);
            app_set_camera_num_brand_function(ipcInfo.ipc_param[j].brand, free_slot);
            changed = true;
        }
    }
    if (changed) {
        app_send_query_configuration_infor();
    }

    /* 2. 按搜索结果刷新 6 个槽位的网络状态 */
    for (uint8_t i = 0; i < LWIP_ETH_MAX_CAMERAS; i++) {
        if (app_get_camera_function(ip, i) < 0) continue;
        if (ipcInfo.ipc_num == 0) {
            det_set_camera_status(i, NET_STATUS_FAULT);
        } else {
            uint8_t found = 0;
            for (uint8_t j = 0; j < ipcInfo.ipc_num && j < IPC_NUM_MAX; j++) {
                if (onvif_match_ip(ipcInfo.ipc_param[j].ip, ip) < 0) {
                    found = 1;
                    break;
                }
            }
            det_set_camera_status(i, found ? NET_STATUS_NORMAL : NET_STATUS_FAULT);
        }
    }
    (void)cmac;
}

/*
*********************************************************************************************************
*    函 数 名: onvif_init
*    功能说明: 创建UDP线程
*    形    参: 
*    返 回 值: 0 UDP创建成功
*********************************************************************************************************
*/
unsigned char onvif_init(void)
{                         
    BaseType_t res;                                        
    if(s_onvif_exit_req){ return 0; }                 /* 有任务待回收, 本轮先不创建 */
    if(Onvif_Task_Handler != NULL){ return pdPASS; }  /* 已存在, 不重复创建 */

    res = xTaskCreate(  (TaskFunction_t )onvif_thread,
                        (const char *   )"onvif_thread",
                        (uint16_t       )ONVIF_STK_SIZE,
                        (void *         )NULL,
                        (UBaseType_t    )ONVIF_PRIO,
                        (TaskHandle_t * )&Onvif_Task_Handler);

    if (res != pdPASS)
    {
        printf("onvif_thread: xTaskCreate failed\n");
        Onvif_Task_Handler = NULL;
        s_onvif_udp_status = LWIP_UDP_NO_CONNECT;
    }

    return res;
}

/*
*********************************************************************************************************
*    函 数 名: onvif_udp_start
*    功能说明: udp启动函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void onvif_udp_start(void)
{
    /* 创建TCP客户端 */
    s_onvif_udp_reset = 0;
    s_onvif_udp_status = LWIP_UDP_INIT_CONNECT;
    memset(&ipcInfo, 0, sizeof(IPC_Info_t));  // 全部参数初始化为0
    onvif_init();
    if(ONVIF_DEBUG)  printf("onvif_udp_start...\n");
    
}
/*
*********************************************************************************************************
*    函 数 名: onvif_tcp_stop
*    功能说明: tcp客户端停止函数
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void onvif_udp_stop(void)
{
    onvif_udp_request_reset();
}

void onvif_udp_request_reset(void)
{
    if (Onvif_Task_Handler != NULL) s_onvif_udp_reset = 1;
    else s_onvif_udp_status = LWIP_UDP_NO_CONNECT;
}

uint8_t onvif_udp_get_state(void)
{
    return s_onvif_udp_status;
}

void onvif_udp_set_state(uint8_t state)
{
    s_onvif_udp_status = state;
}

uint8_t onvif_udp_is_running(void)
{
    return (Onvif_Task_Handler != NULL && s_onvif_exit_req == 0) ? 1U : 0U;
}

/*
*********************************************************************************************************
*    函 数 名: onvif_udp_delete
*    功能说明: 回收已停到安全点的ONVIF搜索任务; 须由 eth 任务等其它任务上下文周期调用,
*              在外部上下文 vTaskDelete 并复位状态, 立即回收栈/TCB, 避免自删除延迟回收
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void onvif_udp_delete(void)
{
    TaskHandle_t h;

    if(s_onvif_exit_req == 0){ return; }

    taskENTER_CRITICAL(&s_onvif_mux);    /*进入临界区*/
    h = Onvif_Task_Handler;
    Onvif_Task_Handler = NULL;
    s_onvif_exit_req = 0;
    taskEXIT_CRITICAL(&s_onvif_mux);    /*退出临界区*/

    s_onvif_udp_status = LWIP_UDP_NO_CONNECT;

    if(h != NULL){ vTaskDelete(h); }
}

/*
*********************************************************************************************************
*    函 数 名: onvif_search_timer_function
*    功能说明: onvif 搜索时间
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void onvif_search_timer_function(void)
{
    if(ipcInfo.onvif_times != 0)
    {
        ipcInfo.onvif_times--;
        if(ipcInfo.onvif_times == 0)
        {
            ipcInfo.onvif_times = app_get_onvif_time();
            ipcInfo.search_flag |= ONVIF_START|ONVIF_INIT;
            if(ONVIF_DEBUG)  printf("onvif_search_start...\n");
        }
    }
}
/*
*********************************************************************************************************
*    函 数 名: onvif_search_start_function
*    功能说明: onvif 开始
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
void onvif_search_start_function(void)
{
    ipcInfo.onvif_times = app_get_onvif_time();
    ipcInfo.search_flag |= ONVIF_START|ONVIF_INIT;
    if(ONVIF_DEBUG)  printf("onvif_search_start...\n");
}

/*
*********************************************************************************************************
*    函 数 名: onvif_save_ipc_info
*    功能说明: 将搜索到的摄像机 IP 保存到指定槽位（仅允许 0..5）
*    形    参: ip-点分十进制字符串 id-槽位号
*    返 回 值: 无
*********************************************************************************************************
*/
void onvif_save_ipc_info(char *ip, uint8_t id)
{
    if (ip == NULL || id >= LWIP_ETH_MAX_CAMERAS) return;
    unsigned int a = 0, b = 0, c = 0, d = 0;
    if (sscanf(ip, "%u.%u.%u.%u", &a, &b, &c, &d) == 4 && a < 256U && b < 256U && c < 256U && d < 256U) {
        uint8_t addr[4] = {(uint8_t)a, (uint8_t)b, (uint8_t)c, (uint8_t)d};
        app_set_camera_num_function(addr, id);
    }
}

/*
*********************************************************************************************************
* 名    称: onvif_set_search_flag
* 功    能：设置标志位
* 入口参数：flag 标志位
* 返回参数：无
* 说    明：0：禁止   1：允许
*********************************************************************************************************
*/
void onvif_set_search_flag(uint8_t flag)  // 
{
    ipcInfo.search_flag |= flag;
}
uint8_t onvif_get_search_flag(void)    
{
    return ipcInfo.search_flag;
}

/*
*********************************************************************************************************
* 名    称: onvif_get_ipc_appoint_ip
* 功    能：指定id的摄像头IP
* 入口参数：buf 数组   id:编号
* 返回参数：无
* 说    明：
*********************************************************************************************************
*/
void onvif_get_ipc_appoint_ip(char *buf,uint8_t id)    // 指定id的摄像头IP
{
    if (buf == NULL) return;
    if (id >= IPC_NUM_MAX) { buf[0] = '\0'; return; }
    sprintf(buf,"%d.%d.%d.%d", ipcInfo.ipc_param[id].ip[0],ipcInfo.ipc_param[id].ip[1],ipcInfo.ipc_param[id].ip[2],ipcInfo.ipc_param[id].ip[3]);
//    sprintf(buf,"%s",ipcInfo.ip[id]);

}
/*
*********************************************************************************************************
* 名    称: onvif_get_ipc_num
* 功    能：获取IPC数量
* 入口参数：
* 返回参数：ipcInfo.ipc_num  数量
* 说    明： 
*********************************************************************************************************
*/
uint8_t onvif_get_ipc_num(void)    
{
    return ipcInfo.ipc_num;
}
/*
*********************************************************************************************************
* 名    称: onvif_get_ipc_param
* 功    能：获取IPC信息
* 入口参数：
* 返回参数：ipcInfo.ipc_num  数量
* 说    明： 
*********************************************************************************************************
*/
IPC_Info_t *onvif_get_ipc_param(void)
{
    return &ipcInfo;
}
/*
*********************************************************************************************************
* 名    称: onvif_match_camera_ip
* 功    能：摄像头IP比较,判断是否收到重复的IP地址
* 入口参数：
* 返回参数：ipcInfo.ipc_num  数量
* 说    明： 
*********************************************************************************************************
*/
int8_t onvif_match_camera_ip(uint8_t *ip)
{
    int8_t  ret   = 0;
    uint8_t index = 0;
        
    for (index = 0; index < IPC_NUM_MAX; index++)
    {    
        if(memcmp(ipcInfo.ipc_param[index].ip,ip,4) == 0)
        {
            ret = -1;
            break;
        }
    }
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: onvif_match_ip
*    功能说明: 判断两个IP是否相同
*    形    参: 
*    返 回 值: 
*********************************************************************************************************
*/
int8_t onvif_match_ip(uint8_t *ip1,uint8_t *ip2)
{
    int8_t  ret   = 0;
    if(memcmp(ip2,ip1,4) == 0)
        ret = -1;

    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: onvif_get_ipc_mac_info
*    功能说明: 获取指定发现槽位摄像机的 MAC 地址
*    形    参: buff-兼容保留未使用 mac-输出 6 字节 MAC cmd-兼容保留未使用
*    返 回 值: 无
*********************************************************************************************************
*/
void onvif_get_ipc_mac_info(char *buff, uint8_t *mac, uint8_t cmd)
{
    LWIP_UNUSED_ARG(buff);
    LWIP_UNUSED_ARG(cmd);
    if (mac == NULL) return;
    if (ipcInfo.ipc_num > 0) memcpy(mac, ipcInfo.ipc_param[0].mac, 6);
    else memset(mac, 0, 6);
}

/******************************************  (END OF FILE) **********************************************/
