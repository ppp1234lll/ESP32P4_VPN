/*
*********************************************************************************************************
*    函 数 名: 功能配置
*    功能说明: config.h；外设与业务平台功能开关、协议通信参数与调试开关
*    形    参: V1.0
*    返 回 值: 头文件
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-21   --       建立文件；外设模块开关、看门狗调试开关
*        V1.1    2026-12-21   --       删除 LED/KEY/TIMER/WDT/RTC/CTRL_UART/ML353/SHELL 开关，这些模块常驻启用
*        V1.2    2026-12-21   --       增加有线以太网 lwIP 开关
*        V1.3    2026-12-26   --       configUSE_* 宏统一加 #ifndef 保护
*        V1.4    2026-12-26   --       合并原 tasks/inc/appconfig.h
*                                     业务功能开关与协议通信参数，消除重复配置头文件
*        V1.5    2026-12-31   --       新增 configUSE_PHOTO_UPLOAD 宏（默认 1），控制抓拍照片是否上传平台
*        V1.6    2026-12-31   --       configUSE_PHOTO_UPLOAD 默认值改为 0（默认关闭图片上传，仅拍照存 SD 卡）
*        V1.7    2026-12-31   --       新增 configUSE_CTRL_BOARD 宏（默认 1），控制板串口通信与参数上报
*        V1.8    2026-12-31   --       新增 configUSE_CAM_TUNNEL 宏（默认 1），控制 4G 隧道任务（raw 透传+压缩）是否创建
*********************************************************************************************************
*/
#ifndef _CONFIG_H_
#define _CONFIG_H_

/*
*********************************************************************************************************
*                                       功能选择
*********************************************************************************************************
*/
#ifndef configUSE_CHIP_INFO
#define configUSE_CHIP_INFO             1 // 启动打印芯片基础信息与固件配置信息
#endif
#ifndef configUSE_ELOCK
#define configUSE_ELOCK                 1 // 电磁锁
#endif
#ifndef configUSE_RS485
#define configUSE_RS485                 1 // RS485 收发
#endif
#ifndef configUSE_SDCARD
#define configUSE_SDCARD                1 // SD 卡（初始化时给 VDD_IO_5 供电，RS485 共用）
#endif
#ifndef configUSE_UVC
#define configUSE_UVC                   1 // USB 摄像头
#endif
#ifndef configUSE_PHOTO_UPLOAD
#define configUSE_PHOTO_UPLOAD          0 // 图片上传开关：0=关闭（仅拍照存 SD 卡不上传）；1=开启（存 SD 并上传平台）
#endif
#ifndef configUSE_GPS
#define configUSE_GPS                   1 // 北斗 GPS
#endif
#ifndef configUSE_LWIP
#define configUSE_LWIP                  1 // IP101 RMII 有线网口，固定静态 IPv4（不使用 DHCP）
#endif

#ifndef configUSE_DEVICE_TYPE
#define configUSE_DEVICE_TYPE           1 // 设备类型上报开关
#endif
#ifndef configUSE_RS485_TRANSPARENT
#define configUSE_RS485_TRANSPARENT     1 // RS485 透传下发开关
#endif
#ifndef configUSE_EXT_GPS
#define configUSE_EXT_GPS               1 // 外接北斗定位（GPS/经纬度上报）
#endif
#ifndef configUSE_ECM_COMM
#define configUSE_ECM_COMM              0 // 旧单片机 USB ECM(gsm_ecm) 编译开关，保持 0；本工程 4G 数据面走 ml353_rndis USB RNDIS
#endif
#ifndef configUSE_CAM_TUNNEL
#define configUSE_CAM_TUNNEL            1 // 4G 局域网隧道（raw 四层透传 + DATA_Z 上行压缩，摄像机 Web 转发）：1=创建隧道任务，0=不创建
#endif
#ifndef configUSE_ECM_TEST
#define configUSE_ECM_TEST              0 // ECM 配置/拨号验证模式（configUSE_ECM_COMM=1 时有效）
#endif
#ifndef configUSE_AC220V_VOLT
#define configUSE_AC220V_VOLT           0 // 市电电气量（V/A/APOWER/AKW）采集与上报
#endif
#ifndef configUSE_AC220V_COUPLING
#define configUSE_AC220V_COUPLING        0 // 市电光耦检测
#endif
#ifndef configUSE_DC_IN
#define configUSE_DC_IN                 0 // 直流输入电压采集与报警
#endif
#ifndef configUSE_AHT20
#define configUSE_AHT20                 0 // AHT20 温湿度传感器
#endif
#ifndef configUSE_TILT
#define configUSE_TILT                  0 // 倾斜度检测
#endif
#ifndef configUSE_DOOR
#define configUSE_DOOR                  0 // 箱门状态上报(DS 字段)
#endif
#ifndef configUSE_RELAY
#define configUSE_RELAY                 0 // 继电器状态上报(RELAY 字段)
#endif
#ifndef configUSE_BRANCH_PARAM
#define configUSE_BRANCH_PARAM          0 // 支路参数(CHV/CHA/POWER/ELEC)上报
#endif
#ifndef configUSE_MIU
#define configUSE_MIU                   0 // 漏电检测与 MIU 字段上报
#endif
#ifndef configUSE_KEY_WATER
#define configUSE_KEY_WATER             0 // 水浸检测
#endif
#ifndef configUSE_EXT_FAN
#define configUSE_EXT_FAN               0 // 外接风扇
#endif
#ifndef configUSE_CTRL_BOARD
#define configUSE_CTRL_BOARD            1 // 控制板串口通信（UART2，0x0F0F/F0F0 帧，0xE1 轮询参数并上报）
#endif

/* RS485 与 SD 卡共用 VDD_IO_5：sdcard_init() 负责开启该电源域，启用 RS485 时必须保留 SD 卡初始化 */
#if (configUSE_RS485 == 1) && (configUSE_SDCARD == 0)
#error "configUSE_RS485 与 configUSE_SDCARD 共用 VDD_IO_5 电源，启用 RS485 时必须启用 SD 卡初始化"
#endif

/*
*********************************************************************************************************
*                                       协议与通信参数
*********************************************************************************************************
*/
#ifndef UPDATE_CHUNK_SIZE
#define UPDATE_CHUNK_SIZE               (1024 + 2)  // OTA 数据包负载+校验长度
#endif
#ifndef COMM_LOG_TX
#define COMM_LOG_TX                     0   // 平台通信日志：发往平台的帧（0关/1开）
#endif
#ifndef COMM_LOG_RX
#define COMM_LOG_RX                     0   // 平台通信日志：平台收到的帧
#endif
#ifndef COMM_LOG_ACK
#define COMM_LOG_ACK                    0   // 平台通信日志：ACK 与发送结果
#endif
#ifndef COMM_LOG_HEX_MAX
#define COMM_LOG_HEX_MAX                128 // 二进制帧日志最多打印字节数
#endif

/* 上下行链路优先级（沿用参考工程定义） */
#ifndef WIRED_PRIORITY_CONNECTION
#define WIRED_PRIORITY_CONNECTION
#endif
#ifndef WIRELESS_PRIORITY_CONNECTION
#define WIRELESS_PRIORITY_CONNECTION
#endif

/* lwIP 复位类型（对应参考 lwip_comm.h） */
#ifndef LWIP_RESET_NONE
#define LWIP_RESET_NONE                 ((uint8_t)0)
#define LWIP_RESET_STACK                ((uint8_t)1)
#define LWIP_RESET_ETH                  ((uint8_t)2)
#endif

#ifndef LWIP_TCP_CONNECT
#define LWIP_TCP_CONNECT                2   // 以太网 TCP 已连接状态值
#endif

/*
*********************************************************************************************************
*                                       调试开关
*********************************************************************************************************
*/
#define configUSE_WDT_TEST              1 // 启动时创建看门狗测试任务周期喂狗（正式喂狗任务完成后置 0）

#endif
/******************************************  (END OF FILE) **********************************************/
