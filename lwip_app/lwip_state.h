/*
*********************************************************************************************************
*    函 数 名: LWIP 组件公共连接状态定义
*    功能说明: lwip_state.h（统一 TCP/UDP 连接状态宏与有线摄像机槽位上限，替代参考 g_lwipdev 状态值）
*    形    参: V1.0
*    返 回 值: 宏定义
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       建立文件，定义 TCP/UDP 状态宏与 LWIP_ETH_MAX_CAMERAS（本机 6 路摄像机）
*********************************************************************************************************
*/
#ifndef __LWIP_STATE_H__
#define __LWIP_STATE_H__

/* TCP 连接状态（与 main/config.h 的 LWIP_TCP_CONNECT 保持一致） */
#ifndef LWIP_TCP_NO_CONNECT
#define LWIP_TCP_NO_CONNECT         ((uint8_t)0)   /* 未连接 */
#endif
#ifndef LWIP_TCP_INIT_CONNECT
#define LWIP_TCP_INIT_CONNECT       ((uint8_t)1)   /* 正在连接/初始化 */
#endif
#ifndef LWIP_TCP_CONNECT
#define LWIP_TCP_CONNECT            ((uint8_t)2)   /* 已连接 */
#endif

/* UDP 连接状态 */
#ifndef LWIP_UDP_NO_CONNECT
#define LWIP_UDP_NO_CONNECT         ((uint8_t)0)   /* 未连接 */
#endif
#ifndef LWIP_UDP_INIT_CONNECT
#define LWIP_UDP_INIT_CONNECT       ((uint8_t)1)   /* 正在初始化 socket */
#endif
#ifndef LWIP_UDP_CONNECT
#define LWIP_UDP_CONNECT            ((uint8_t)2)   /* UDP 已就绪 */
#endif

/* 本机摄像机槽位数（carema_t.ip[6][4]，访问摄像机参数严禁超过该值） */
#define LWIP_ETH_MAX_CAMERAS        (6U)

#endif
/******************************************  (END OF FILE) **********************************************/
