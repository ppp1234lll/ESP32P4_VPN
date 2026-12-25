/*
*********************************************************************************************************
*    模块名称: ML353 4G 模组 AT 驱动
*    功能说明: UART4，115200 8N1。按 ML307 的 AT 命令集探测模组、SIM 卡和 LTE 注册状态。
*    修改记录 :
*        V1.1    2026-12-21   --       改用 UART4，避免与控制板重复安装 UART2 导致启动失败
*        V1.2    2026-12-25   --       创建 esp_modem 前初始化 lwIP 与默认事件循环，修复 netif 注册事件中止
*********************************************************************************************************
*/
#include "ml353.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "esp_check.h"
#include "esp_event.h"
#include "esp_modem_api.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#ifdef CONFIG_ESP_MODEM_USE_PPP_MODE
#error "ML353 uses AT-only mode without a PPP netif. Disable ESP_MODEM_USE_PPP_MODE in menuconfig."
#endif

static const char *TAG = "ml353";
static SemaphoreHandle_t s_lock;
static esp_modem_dce_t *s_modem;

/*
*********************************************************************************************************
*    函 数 名: ml353_init
*    功能说明: 配置供电和控制脚，创建 esp_modem 通用 AT 设备。开机键、复位脚空闲时均输出低电平。
*********************************************************************************************************
*/
esp_err_t ml353_init(void)
{
    if (s_lock)
    {
        return ESP_OK;
    }

    /* esp_modem 的 PPP netif 会注册 IP_EVENT 事件处理，需要先初始化 lwIP 和默认事件循环 */
    esp_err_t ret = esp_netif_init();
    ESP_RETURN_ON_FALSE(ret == ESP_OK || ret == ESP_ERR_INVALID_STATE, ret, TAG, "lwIP init failed");
    ret = esp_event_loop_create_default();
    ESP_RETURN_ON_FALSE(ret == ESP_OK || ret == ESP_ERR_INVALID_STATE, ret, TAG, "Event loop init failed");

    static StaticSemaphore_t lock_storage;
    gpio_config_t pins = {
        .pin_bit_mask = (1ULL << ML353_PWRKEY_GPIO) | (1ULL << ML353_RESET_GPIO) | (1ULL << ML353_CTRL_GPIO),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_set_level(ML353_PWRKEY_GPIO, 0), TAG, "PWRKEY idle failed");
    ESP_RETURN_ON_ERROR(gpio_set_level(ML353_RESET_GPIO, 0), TAG, "RESET idle failed");
    ESP_RETURN_ON_ERROR(gpio_set_level(ML353_CTRL_GPIO, ML353_CTRL_ON_LEVEL), TAG, "CTRL failed");
    ESP_RETURN_ON_ERROR(gpio_config(&pins), TAG, "Control GPIO init failed");
    vTaskDelay(pdMS_TO_TICKS(ML353_POWER_STABLE_MS));

    esp_modem_dte_config_t dte = ESP_MODEM_DTE_DEFAULT_CONFIG();
    dte.uart_config.port_num = ML353_UART_NUM;
    dte.uart_config.baud_rate = ML353_BAUD_RATE;
    dte.uart_config.tx_io_num = ML353_TX_GPIO;
    dte.uart_config.rx_io_num = ML353_RX_GPIO;
    dte.uart_config.rts_io_num = UART_PIN_NO_CHANGE;
    dte.uart_config.cts_io_num = UART_PIN_NO_CHANGE;
    dte.dte_buffer_size = 1024;
    const esp_modem_dce_config_t dce = ESP_MODEM_DCE_DEFAULT_CONFIG("");
    s_modem = esp_modem_new(&dte, &dce, NULL);
    ESP_RETURN_ON_FALSE(s_modem, ESP_FAIL, TAG, "esp_modem UART%d init failed", ML353_UART_NUM);
    s_lock = xSemaphoreCreateMutexStatic(&lock_storage);
    return ESP_OK;
}

/* esp_modem_command 的 C 回调没有用户参数。互斥锁保证同一时间只有一个请求。 */
typedef struct
{
    const char *cmd;
    char *response;
    size_t size;
    bool overflow;
} ml353_request_t;

static ml353_request_t s_request;

/*
*********************************************************************************************************
*    函 数 名: at_response
*    功能说明: esp_modem 的 UART 回调提供本次命令累计收到的数据，按完整行重新解析，避免分包重复。
*    返 回 值: ESP_ERR_TIMEOUT 表示继续等待，ESP_OK 或 ESP_FAIL 表示收到结束行。
*********************************************************************************************************
*/
static esp_err_t at_response(uint8_t *data, size_t len)
{
    size_t used = 0;
    while (len)
    {
        const uint8_t *end = memchr(data, '\n', len);
        if (!end)
        {
            break;
        }
        size_t n = end - data;
        const char *line = (const char *)data;
        data += n + 1;
        len -= n + 1;
        while (n && line[n - 1] == '\r')
        {
            --n;
        }
        if (!n || (n == strlen(s_request.cmd) && !memcmp(line, s_request.cmd, n)))
        {
            continue;
        }
        if (n == 2 && !memcmp(line, "OK", 2))
        {
            return ESP_OK;
        }
        bool failed = (n == 5 && !memcmp(line, "ERROR", 5)) ||
                      (n == 10 && !memcmp(line, "NO CARRIER", 10)) ||
                      (n >= 11 && (!memcmp(line, "+CME ERROR:", 11) || !memcmp(line, "+CMS ERROR:", 11)));
        if (s_request.response && !s_request.overflow)
        {
            if (used + (used != 0) + n >= s_request.size)
            {
                s_request.overflow = true;
            }
            else
            {
                if (used)
                {
                    s_request.response[used++] = '\n';
                }
                memcpy(s_request.response + used, line, n);
                used += n;
                s_request.response[used] = '\0';
            }
        }
        if (failed)
        {
            return ESP_FAIL;
        }
    }
    return ESP_ERR_TIMEOUT;
}

/* ***************************** 持锁调用 esp_modem，同步等待完整应答 ***************************** */
static esp_err_t at_exchange(const char *cmd, char *response, size_t size, uint32_t timeout_ms)
{
    char tx[258];
    size_t len = strlen(cmd);
    if (len > sizeof(tx) - 2)
    {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(tx, cmd, len);
    tx[len] = '\r';
    tx[len + 1] = '\0';
    s_request = (ml353_request_t){ .cmd = cmd, .response = response, .size = size };
    esp_err_t ret = esp_modem_command(s_modem, tx, at_response, timeout_ms);
    bool overflow = s_request.overflow;
    s_request = (ml353_request_t){0};
    return ret == ESP_OK && overflow ? ESP_ERR_INVALID_SIZE : ret;
}

/*
*********************************************************************************************************
*    函 数 名: ml353_at
*    功能说明: 串行发送一条 AT 文本命令，调用者提供响应缓冲区。禁止夹带第二行命令。
*********************************************************************************************************
*/
esp_err_t ml353_at(const char *cmd, char *response, size_t size, uint32_t timeout_ms)
{
    if (!cmd || strncasecmp(cmd, "AT", 2) != 0 || strpbrk(cmd, "\r\n") ||
        (response == NULL) != (size == 0) || timeout_ms == 0 || timeout_ms > INT32_MAX)
    {
        return ESP_ERR_INVALID_ARG;
    }
    if (response)
    {
        response[0] = '\0';
    }
    if (!s_lock)
    {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(timeout_ms)) != pdTRUE)
    {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t ret = at_exchange(cmd, response, size, timeout_ms);
    xSemaphoreGive(s_lock);
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: wait_at
*    功能说明: 短超时轮询 AT，只有超时才重试。调用时已持有互斥锁。
*********************************************************************************************************
*/
static esp_err_t wait_at(unsigned attempts)
{
    for (unsigned i = 0; i < attempts; ++i)
    {
        esp_err_t ret = at_exchange("AT", NULL, 0, 500);
        if (ret != ESP_ERR_TIMEOUT)
        {
            return ret;
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    return ESP_ERR_TIMEOUT;
}

/*
*********************************************************************************************************
*    函 数 名: start_or_reset
*    功能说明: GPIO 高脉冲经 NPN 拉低模组输入，释放后最多探测 30 次。仅显式复位时操作 RESET_N。
*********************************************************************************************************
*/
static esp_err_t start_or_reset(bool reset)
{
    if (!s_lock || xSemaphoreTake(s_lock, 0) != pdTRUE)
    {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = reset ? ESP_ERR_TIMEOUT : wait_at(4);
    if (ret == ESP_ERR_TIMEOUT)
    {
        gpio_num_t pin = reset ? ML353_RESET_GPIO : ML353_PWRKEY_GPIO;
        ESP_LOGI(TAG, "%s pulse on GPIO%d", reset ? "RESET" : "PWRKEY", pin);
        ret = gpio_set_level(pin, 1);
        if (ret == ESP_OK)
        {
            vTaskDelay(pdMS_TO_TICKS(reset ? ML353_RESET_MS : ML353_PWRKEY_MS));
            ret = gpio_set_level(pin, 0);
        }
        if (ret == ESP_OK)
        {
            vTaskDelay(pdMS_TO_TICKS(500));
            ret = wait_at(30);
        }
    }
    if (ret == ESP_OK)
    {
        ret = at_exchange("ATE0", NULL, 0, ML353_AT_TIMEOUT_MS);
    }
    xSemaphoreGive(s_lock);
    return ret;
}

/* ***************************** 探测并启动模组 ***************************** */
esp_err_t ml353_start(void)
{
    return start_or_reset(false);
}

/* ***************************** 硬件复位并重新同步 ***************************** */
esp_err_t ml353_reset(void)
{
    return start_or_reset(true);
}

/* ***************************** 查询 SIM 卡是否就绪 ***************************** */
esp_err_t ml353_sim_ready(bool *ready)
{
    if (!ready)
    {
        return ESP_ERR_INVALID_ARG;
    }
    char buf[128];
    char state[24];
    *ready = false;
    esp_err_t ret = ml353_at("AT+CPIN?", buf, sizeof(buf), ML353_AT_TIMEOUT_MS);
    if (ret != ESP_OK)
    {
        return ret;
    }
    const char *line = strstr(buf, "+CPIN:");
    if (!line || sscanf(line, "+CPIN: %23[^\r\n]", state) != 1)
    {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *ready = strcmp(state, "READY") == 0;
    return ESP_OK;
}

/* ***************************** 查询信号强度与误码率原始值 ***************************** */
esp_err_t ml353_get_signal(int *rssi, int *ber)
{
    if (!rssi || !ber)
    {
        return ESP_ERR_INVALID_ARG;
    }
    char buf[128];
    esp_err_t ret = ml353_at("AT+CSQ", buf, sizeof(buf), ML353_AT_TIMEOUT_MS);
    if (ret != ESP_OK)
    {
        return ret;
    }
    int signal, errors;
    const char *line = strstr(buf, "+CSQ:");
    if (!line || sscanf(line, "+CSQ: %d , %d", &signal, &errors) != 2 ||
        ((signal < 0 || signal > 31) && signal != 99) ||
        ((errors < 0 || errors > 7) && errors != 99))
    {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *rssi = signal;
    *ber = errors;
    return ESP_OK;
}

/* ***************************** 查询 LTE 注册状态，忽略单字段主动上报 ***************************** */
esp_err_t ml353_get_registration(int *stat)
{
    if (!stat)
    {
        return ESP_ERR_INVALID_ARG;
    }
    char buf[256];
    esp_err_t ret = ml353_at("AT+CEREG?", buf, sizeof(buf), ML353_AT_TIMEOUT_MS);
    if (ret != ESP_OK)
    {
        return ret;
    }
    const char *line = buf;
    while ((line = strstr(line, "+CEREG:")) != NULL)
    {
        int mode, status;
        line += strlen("+CEREG:");
        if (sscanf(line, " %d , %d", &mode, &status) == 2 && mode >= 0 && mode <= 5 &&
            status >= 0 && status <= 10)
        {
            *stat = status;
            return ESP_OK;
        }
    }
    return ESP_ERR_INVALID_RESPONSE;
}

/*
*********************************************************************************************************
*    函 数 名: ml353_test_task
*    功能说明: 查询模组型号，等待 SIM 就绪和网络注册。只查询状态，不拨号、不发送业务数据。
*********************************************************************************************************
*/
static void ml353_test_task(void *arg)
{
    esp_err_t ret = ml353_start();
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "AT startup failed: %s (check power, TX/RX and baud rate)", esp_err_to_name(ret));
        vTaskDelete(NULL);
        return;
    }

    char model[128];
    ESP_LOGI(TAG, "AT ready");
    if (ml353_at("AT+CGMM", model, sizeof(model), ML353_AT_TIMEOUT_MS) == ESP_OK)
    {
        ESP_LOGI(TAG, "Model: %s", model);
    }
    for (int i = 0; i < 15; ++i)
    {
        bool ready;
        int rssi, ber, stat;
        ret = ml353_sim_ready(&ready);
        if (ret != ESP_OK || !ready)
        {
            ESP_LOGW(TAG, "SIM not ready (%s)", ret == ESP_OK ? "check PIN" : esp_err_to_name(ret));
        }
        else
        {
            if (ml353_get_signal(&rssi, &ber) == ESP_OK)
            {
                ESP_LOGI(TAG, "SIM ready, CSQ: %d,%d", rssi, ber);
            }
            ret = ml353_get_registration(&stat);
            if (ret == ESP_OK)
            {
                ESP_LOGI(TAG, "CEREG status: %d", stat);
                if (stat == 1 || stat == 5)
                {
                    ESP_LOGI(TAG, "LTE registered (%s)", stat == 1 ? "home" : "roaming");
                    vTaskDelete(NULL);
                    return;
                }
            }
            else
            {
                ESP_LOGW(TAG, "CEREG query failed: %s", esp_err_to_name(ret));
            }
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    ESP_LOGW(TAG, "LTE registration not confirmed");
    vTaskDelete(NULL);
}

/* ***************************** 启动一次独立的 AT 自检任务 ***************************** */
esp_err_t ml353_test(void)
{
    if (!s_lock)
    {
        return ESP_ERR_INVALID_STATE;
    }
    return xTaskCreate(ml353_test_task, "ml353_test", 4096, NULL, 4, NULL) == pdPASS
           ? ESP_OK : ESP_ERR_NO_MEM;
}
/******************************************  (END OF FILE) **********************************************/
