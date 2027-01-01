/*
*********************************************************************************************************
*    函 数 名: 4G 内网穿透隧道客户端(摄像机 Web 页面透传)
*    功能说明: cam_tunnel.h
*    形    参: V2.9
*    返 回 值: 提供隧道任务入口、参数变更通知、运行状态与摄像机网络状态查询接口
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-11-28   zb/zh    新增: 设备经 4G 连接隧道服务器, 把浏览器 HTTP 请求透传到有线侧摄像机,
*                                      默认过滤视频流/抓图/大文件; 帧格式与 Tools/tunnel/tunnel_server.py 一致
*        V1.1    2026-11-28   zb/zh    补充转发目标说明: cam_ip=127.0.0.1 转发到单片机自身 web(回环), 否则转发摄像机
*        V1.2    2026-11-28   zb/zh    转发目标改由 tunnel_param_t.mode 决定(本机/摄像机二选一)
*        V1.3    2026-11-30   zb/zh    转发目标自动: 本机 web + 已配置 IP 的全部摄像机(最多 6 台), 服务器按浏览器端口区分;
*                                      新增摄像机连通状态查询 cam_tunnel_get_cam_state()(供网页提示"摄像机IP不通")
*        V1.4    2026-11-30   zb/zh    摄像机网络状态改为直接取程序已有的检测结果(不再自行探测); 转发前先判断,
*                                      网络故障的摄像机不转发、直接回"网络故障"页
*        V1.5    2026-11-30   zb/zh    转发目标说明更新: 8080 端口按保存的目标(tunnel_param_t.mode)转发, 路径 /__tunnel/ 为
*                                      远程切换页; 8081~8086 固定摄像机 1~6
*        V1.6    2026-11-30   zb/zh    按最终方案收回: 只走 8080 一个端口、一次只转一个通道, 删除远程切换页与 8081~8086 说明
*        V1.7    2026-11-30   zb/zh    拦截关键字表补充说明: /static/ 开头的静态资源不做关键字过滤("preview" 会误拦大华登录页脚本包)
*        V1.8    2026-12-07   zb/zh    新增 cam_tunnel_get_speed(): 读取最近统计周期的上/下行速率(KB/s), 供现场测速与网页显示
*        V1.9    2026-12-08   zb/zh    删除 V1.8 加入的 cam_tunnel_get_speed() 测速接口声明(测速已完成)
*        V1.9    2026-12-26   --       摄像机 4G 隧道接口声明（configUSE_ECM_COMM=0 默认停用）
*        V2.3    2026-12-31   --       按 GD32 通用版 V2.2 协议在 ESP 上完整实现(raw 四层透传 + DATA_Z 上行压缩);
*                                      接口不变, 说明更新为 RNDIS/有线网口绑定与 ESP 侧事件循环
*        V2.8    2027-01-01   --       恢复短周期速率快照与压缩诊断接口
*        V2.9    2027-01-01   --       增加隧道分段字节计数、TCP 窗口和 ACK 快照
*    Copyright (C), 2026-2026, 蜂鸟 www.flybee.com
*********************************************************************************************************
*/
#ifndef _CAM_TUNNEL_H_
#define _CAM_TUNNEL_H_

#include "stdint.h"
#include "tunnel_diag.h"

/* ---------------- 可调参数 ---------------- */

/* 转发目标说明(纯净 B 方案):
 *   目标 0        本机自身 web(固定 127.0.0.1:80, 走 lwIP 回环, 需 LWIP_NETIF_LOOPBACK=1)
 *   目标 1~6      摄像机 1~6: 取网页"摄像头参数""摄像机账号"页保存的 IP 与 HTTP 端口, IP 未配置(0.x.x.x)的
 *                 位置不转发。
 * 每一路 raw 流的目标由 PC 助手在握手时指定, 服务器把它编在 sid 的 bit12~14; 设备网页保存的转发目标
 * (tunnel_param_t.mode)已不再参与转发。隧道对字节流不做任何解析或改写(HTTP/WebSocket/插件协议都原样过)。
 * 设备 -> 服务器方向的 DATA 帧在服务器同意后压缩成 DATA_Z 帧(算法见 tun_deflate.c)。
 *
 * ESP 侧实现要点(对应 GD32 General_Version/main cam_tunnel.c V2.2):
 *   - 单任务 lwIP BSD socket 非阻塞事件循环(select 唤醒), 隧道 socket 绑定 4G RNDIS 网卡、目标 socket 绑定有线网口;
 *   - 并发上限 6 路(浏览器单 origin 最多 6 条连接), 单路空闲 5 分钟;
 *   - 失败只向服务器回 FRAME_CLOSE(不发 HTTP 错误页, 避免污染 raw 字节流), 由 PC 助手给浏览器回 502。 */

/* 可转发的摄像机台数(= app.h 中 carema_t 的 ip[6][4]) */
#define CAM_TUNNEL_CAM_MAX              6

/* 同时转发的浏览器连接数。浏览器对同一主机最多 6 条并发连接, 取 6 可避免页面资源被拒 */
#define CAM_TUNNEL_MAX_STREAMS          6

/* 隧道运行状态(cam_tunnel_get_state 返回值) */
typedef enum
{
    CAM_TUNNEL_ST_OFF = 0,      /* 参数 enable=0, 未启用 */
    CAM_TUNNEL_ST_WAIT_NET,     /* 等待 4G(RNDIS) 网卡就绪 */
    CAM_TUNNEL_ST_CONNECTING,   /* 正在连接隧道服务器 */
    CAM_TUNNEL_ST_CONNECTED,    /* 隧道已建立 */
    CAM_TUNNEL_ST_AUTH_FAIL,    /* 服务器拒绝(令牌不一致), 正在重试 */
    CAM_TUNNEL_ST_RETRY,        /* 连接失败, 等待重试 */
} cam_tunnel_state_e;

/* ---------------- 接口 ---------------- */

/* 隧道任务入口(由 start.c 在 configUSE_CAM_TUNNEL=1 时创建) */
void cam_tunnel_task(void *pvParameters);

/* 参数被网页/平台修改后调用: 隧道任务会断开当前连接并按新参数重连(任意任务上下文可调用) */
void cam_tunnel_reload(void);

/* 当前运行状态 */
cam_tunnel_state_e cam_tunnel_get_state(void);

/* 运行统计: blocked-累计拦截次数(纯净 B 恒 0, 保留接口兼容), bytes-累计双向转发字节数,
 * streams-当前并发路数(可为 NULL) */
void cam_tunnel_get_stat(uint32_t *blocked, uint32_t *bytes, uint8_t *streams);

/* 摄像机连通状态(cam_tunnel_get_cam_state 返回值) */
#define CAM_TUNNEL_CAM_UNKNOWN       0   /* 未探测 / 该位置未配置摄像机 */
#define CAM_TUNNEL_CAM_OK            1   /* 摄像机 web 端口可连 */
#define CAM_TUNNEL_CAM_FAIL          2   /* 摄像机 IP 不通 */

/* 摄像机连通状态: idx = 摄像机序号 0~5(对应网页"摄像头参数"页的摄像机 1~6), 返回 CAM_TUNNEL_CAM_xxx。
 * 不自行探测, 直接取程序已有的摄像机检测结果(Ping/端口扫描/RTSP/ONVIF 经 det_set_camera_status() 写入,
 * 网线断开按故障)。转发前据此判断: 故障的摄像机不连接、直接回 CLOSE */
uint8_t cam_tunnel_get_cam_state(uint8_t idx);

/* 诊断开关: 允许(1, 默认)/禁止(0) 发送方向 CAPS 压缩; 切换后会断开重连, 用于对比真实上行带宽 */
void cam_tunnel_set_lz(uint8_t enable);
uint8_t cam_tunnel_get_lz(void);

/* 最近一个约 1 秒的采样周期，速率为 KiB/s，耗时为本周期累计毫秒数 */
typedef struct
{
    uint32_t app_kib;
    uint32_t tx_kib;
    uint32_t rndis_kib;
    uint32_t compression_ms;
    uint32_t submit_ms;
    uint32_t send_busy;
    uint32_t rndis_errors;
    uint32_t queued;
    uint32_t lz_on;
    uint32_t tick_ms;
    uint32_t session;
    uint32_t app_bytes;
    uint32_t lz_in;
    uint32_t lz_out;
    uint32_t comp_us;
    uint32_t tx_bytes;
    uint32_t usb_bytes;
    uint32_t usb_us;
    uint32_t usb_err;
    uint32_t busy_total;
    uint32_t ack_kib;
    tunnel_tcp_info_t tcp;
} cam_tunnel_speed_t;

/* 读取速度快照，离线时返回全零 */
cam_tunnel_speed_t cam_tunnel_get_speed(void);

#endif
/******************************************  (END OF FILE) **********************************************/
