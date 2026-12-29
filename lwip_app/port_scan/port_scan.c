/*
*********************************************************************************************************
*    函 数 名: 摄像机常用端口扫描模块
*    功能说明: port_scan.c（移植自参考工程 Middlewares/lwip/lwip_app/port_scan/port_scan.c）
*    形    参: V1.0
*    返 回 值: 摄像机常用端口非阻塞扫描，扫描结果写入 det_set_camera_status
*    修改记录 :
*        版本号   日期          作者     说明
*        V1.0    2026-12-28   --       移植到 LWIP/port_scan：改用 ESP-IDF BSD socket(fcntl/select/SO_ERROR)，
*                                     摄像机槽位上限由参考 10 修正为本机 6（防 app_get_camera_function 越界），
*                                     内部采用 HAL_GetTick 计时，不再依赖外部 SysTick 调用 timer_function
*        V1.1    2026-12-28   --       删除移植残留的无效标签行 sg_port_scan_t.ipc_time_reset:
*                                     （结构体无该成员，导致 -Werror 编译失败）
*********************************************************************************************************
*/
#include "main.h"
#include "port_scan.h"
#include "lwip_state.h"
#include "lwip/sockets.h"

#define PORT_SCAN_DEBUG         0

/* 常见摄像头使用的端口列表 */
static const uint16_t camera_ports[] = {80, 554, 8000, 37777, 5000, 8080, 8899};
#define CAMERA_PORTS_NUM        ((uint8_t)(sizeof(camera_ports) / sizeof(camera_ports[0])))
#define PORT_SCAN_ROUND_MS      (30000U)    /* 每轮扫描间隔 30s */
#define PORT_SCAN_STEP_MS       (100U)      /* 相邻端口扫描间隔 100ms */
#define PORT_SCAN_TIMEOUT_MS    (300)       /* 单端口 connect 超时(ms)，局域网关闭端口 RST 立即返回 */

typedef struct
{
    uint8_t  ipc_next;                      /* 1-本轮扫描进行中 0-等待下一轮 */
    uint8_t  ipc_idx;                       /* 当前扫描的摄像机槽位(0..5) */
    uint8_t  port_idx;                      /* 当前端口下标 */
    uint8_t  result;                        /* 端口扫描位图结果 */
    uint8_t  inited;
    uint32_t round_start_ms;                /* 本轮结束/空闲起点 */
    uint32_t step_ms;                       /* 上一次端口探测时刻 */
} port_scan_t;

static port_scan_t sg_port_scan_t;

/*
*********************************************************************************************************
*    函 数 名: port_scan_timer_function
*    功能说明: 兼容保留接口（计时已内置到 port_scan_detection_function，基于 HAL_GetTick）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void port_scan_timer_function(void)
{
}

/*
*********************************************************************************************************
*    函 数 名: port_scan_reset_state
*    功能说明: 复位端口扫描状态机（停止调度或重新开始时使用）
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void port_scan_reset_state(void)
{
    memset(&sg_port_scan_t, 0, sizeof(sg_port_scan_t));
}

/*
*********************************************************************************************************
*    函 数 名: port_scan_detection_function
*    功能说明: 端口扫描状态机：每次调用最多探测一个端口，避免长时间占用 eth 任务
*    形    参: 无
*    返 回 值: 无
*********************************************************************************************************
*/
void port_scan_detection_function(void)
{
    uint8_t ip[4] = {0};
    uint8_t ret;

    if (sg_port_scan_t.ipc_next == 0) {
        if (!sg_port_scan_t.inited || (HAL_GetTick() - sg_port_scan_t.round_start_ms) >= PORT_SCAN_ROUND_MS) {
            sg_port_scan_t.inited = 1;
            sg_port_scan_t.round_start_ms = HAL_GetTick();
            sg_port_scan_t.ipc_idx = 0;
            sg_port_scan_t.port_idx = 0;
            sg_port_scan_t.result = 0;
            sg_port_scan_t.ipc_next = 1;
        }
        return;
    }

    if ((HAL_GetTick() - sg_port_scan_t.step_ms) < PORT_SCAN_STEP_MS) return;
    sg_port_scan_t.step_ms = HAL_GetTick();

    /* 未配置 IP 的摄像机直接跳过 */
    if (app_get_camera_function(ip, sg_port_scan_t.ipc_idx) != 0) {
        det_set_camera_status(sg_port_scan_t.ipc_idx, NET_STATUS_NO_IP);
        goto next_camera;
    }

    ret = (uint8_t)port_scan_start(ip, camera_ports[sg_port_scan_t.port_idx]);
    if (ret == 0) {
        sg_port_scan_t.result |= (uint8_t)(1U << sg_port_scan_t.port_idx);
    }
    sg_port_scan_t.port_idx++;
    if (sg_port_scan_t.port_idx < CAMERA_PORTS_NUM) return;

    det_set_camera_status(sg_port_scan_t.ipc_idx,
                          (sg_port_scan_t.result != 0) ? NET_STATUS_NORMAL : NET_STATUS_FAULT);
    sg_port_scan_t.result = 0;
    sg_port_scan_t.port_idx = 0;

next_camera:
    sg_port_scan_t.ipc_idx++;
    if (sg_port_scan_t.ipc_idx >= LWIP_ETH_MAX_CAMERAS) {
        sg_port_scan_t.ipc_idx = 0;
        sg_port_scan_t.ipc_next = 0;
        sg_port_scan_t.round_start_ms = HAL_GetTick();
    }
}

/*
*********************************************************************************************************
*    函 数 名: port_scan_start
*    功能说明: 对指定 IP:port 执行一次非阻塞 TCP 连接探测
*    形    参: ip-目标 IP 数组 port-目标端口号
*    返 回 值: 0-端口开放 -1-端口关闭/超时 -2-socket 创建失败或参数无效
*********************************************************************************************************
*/
int8_t port_scan_start(uint8_t ip[4], int port)
{
    if (ip == NULL || port <= 0 || port > 65535) return -2;

    int g_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (g_sock < 0) return -2;

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons((uint16_t)port);
    server_addr.sin_addr.s_addr = htonl(((uint32_t)ip[0] << 24) | ((uint32_t)ip[1] << 16) |
                                       ((uint32_t)ip[2] << 8) | (uint32_t)ip[3]);

    int flags = fcntl(g_sock, F_GETFL, 0);
    (void)fcntl(g_sock, F_SETFL, flags | O_NONBLOCK);

    int8_t ret = -1;
    int c = connect(g_sock, (struct sockaddr *)&server_addr, sizeof(server_addr));
    if (c == 0) {
        ret = 0;    /* 局域网内立即连接成功 */
    } else if (errno == EINPROGRESS) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(g_sock, &wfds);
        struct timeval timeout = { .tv_sec = PORT_SCAN_TIMEOUT_MS / 1000,
                                   .tv_usec = (PORT_SCAN_TIMEOUT_MS % 1000) * 1000 };
        if (select(g_sock + 1, NULL, &wfds, NULL, &timeout) == 1 && FD_ISSET(g_sock, &wfds)) {
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            if (getsockopt(g_sock, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                ret = 0;    /* 必须检查 SO_ERROR，非阻塞 connect 被拒时 select 同样返回可写 */
            }
        }
    }

    if (PORT_SCAN_DEBUG) {
        printf("port_scan %u.%u.%u.%u:%d -> %d\n", ip[0], ip[1], ip[2], ip[3], port, ret);
    }
    close(g_sock);
    return ret;
}

/******************************************  (END OF FILE) **********************************************/
