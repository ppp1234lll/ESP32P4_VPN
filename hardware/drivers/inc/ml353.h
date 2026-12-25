/*
*********************************************************************************************************
*    模块名称: ML353 4G 模组 AT 驱动
*    功能说明: 使用 ML307 通用 AT 命令。原理图 TXD、RXD 以模组为参照，MCU 侧收发方向相反。
*              Q6、Q10 反相，MCU 输出高电平时分别拉低模组 PWRKEY、RESET_N。
*********************************************************************************************************
*/
#ifndef DRIVERS_ML353_H
#define DRIVERS_ML353_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_err.h"

#define ML353_UART_NUM           UART_NUM_4     // UART2 由控制板占用
#define ML353_BAUD_RATE          115200
#define ML353_TX_GPIO            GPIO_NUM_10    // MCU TX -> 4G-RXD
#define ML353_RX_GPIO            GPIO_NUM_11    // MCU RX <- 4G-TXD
#define ML353_CTRL_GPIO          GPIO_NUM_7
#define ML353_CTRL_ON_LEVEL      1              // 4G_CTRL 高电平开启供电
#define ML353_POWER_STABLE_MS    200            // 等待 VBAT 稳定
#define ML353_RESET_GPIO         GPIO_NUM_8
#define ML353_PWRKEY_GPIO        GPIO_NUM_9

/* 参考 ML307 系列硬件兼容性手册，具体脉宽以所用 ML353 版本为准。 */
#define ML353_PWRKEY_MS          2500
#define ML353_RESET_MS           400
#define ML353_AT_TIMEOUT_MS      2000

/* 在应用启动时初始化一次，开机和复位期间串行化所有 AT 请求。 */
esp_err_t ml353_init(void);
esp_err_t ml353_start(void);                     // 先探测 AT，无应答才触发一次开机
esp_err_t ml353_reset(void);                     // 硬件复位并等待 AT 就绪

/* 单条文本指令最多 256 字节，不含回车换行。响应去除回显、空行和末尾 OK，可用 NULL, 0 忽略。
 * 多行响应以换行符分隔，缓冲区不足返回 ESP_ERR_INVALID_SIZE。同步命令期间可能混入主动上报。
 * 例如 ml353_at("AT+CGMM", buf, sizeof(buf), 2000)，不用于透传和等待 > 提示符的命令。 */
esp_err_t ml353_at(const char *cmd, char *response, size_t size, uint32_t timeout_ms);
esp_err_t ml353_sim_ready(bool *ready);          // AT+CPIN?
esp_err_t ml353_get_signal(int *rssi, int *ber); // AT+CSQ，99 表示未知
esp_err_t ml353_get_registration(int *stat);     // AT+CEREG?，1 本地注册，5 漫游注册
esp_err_t ml353_test(void);                      // 启动一次性自检任务

#endif
/******************************************  (END OF FILE) **********************************************/
