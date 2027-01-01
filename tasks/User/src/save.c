/*
*********************************************************************************************************
*    模块名称: 参数存储模块（NVS 分区 nvs_cfg 实现）
*    说明: 替换参考工程的 SPI Flash / 内部 Flash 存储。各参数以 blob 存于命名空间 "save"。
*          读接口约定与参考一致：0=读到有效参数，-1=无有效参数并已写入出厂默认值。
*    修改记录 :
*        V1.0    2026-12-26   --       以 nvs_cfg 分区 NVS blob 读写替换参考 SPI Flash 参数存储
*        V1.1   2026-12-26   --       头文件引用统一：汇总头改引 main.h、功能开关引 config.h（删除重复的
*                                     app_biz.h/appconfig.h）
*        V1.2   2026-12-28   --       出厂默认参数对齐参考工程：设备名称默认留空（不再预填 HARD_NO_STR）、
*                                     设备 ID 按参考持久化并回退 DEFALUT_DEVICE_ID、阈值灯光时段默认 0
*        V1.3    2026-12-31   --       按令牌有效长度复制，保留末尾零与原存储格式
*        V1.4    2027-01-01   --       新增 4G SIM 首选卡槽 NVS 读写（sim_pref：-1=自动，0=SIM1 插卡，1=SIM2 贴片卡）
*********************************************************************************************************
*/
#include "main.h"

static const char *TAG_SAVE = "save_nvs";
static nvs_handle_t s_nvs_handle = 0;
static bool s_nvs_opened = false;
static SemaphoreHandle_t s_nvs_mutex = NULL;
static portMUX_TYPE s_nvs_init_mux = portMUX_INITIALIZER_UNLOCKED;

#define SAVE_NVS_PART   "nvs_cfg"
#define SAVE_NVS_NS     "save"
#define TUN_TOKEN_KEY   "tun_tok"
#define BOOT_OTA_KEY    "boot_ota"
#define SIM_PREF_KEY    "sim_pref"

/*******************************************************************************************************
*    函 数 名: save_lock
*    功能说明: save_lock（业务接口实现）
*    形    参: 无
*    返 回 值: static void
*******************************************************************************************************/
static void save_lock(void)
{
    if (s_nvs_mutex == NULL) {
        portENTER_CRITICAL(&s_nvs_init_mux);
        if (s_nvs_mutex == NULL) s_nvs_mutex = xSemaphoreCreateMutex();
        portEXIT_CRITICAL(&s_nvs_init_mux);
    }
    if (s_nvs_mutex) xSemaphoreTake(s_nvs_mutex, portMAX_DELAY);
}

/*******************************************************************************************************
*    函 数 名: save_unlock
*    功能说明: save_unlock（业务接口实现）
*    形    参: 无
*    返 回 值: static void
*******************************************************************************************************/
static void save_unlock(void)
{
    if (s_nvs_mutex) xSemaphoreGive(s_nvs_mutex);
}

/*******************************************************************************************************
*    函 数 名: save_nvs_open_locked
*    功能说明: save_nvs_open_locked（业务接口实现）
*    形    参: 无
*    返 回 值: static esp_err_t
*******************************************************************************************************/
static esp_err_t save_nvs_open_locked(void)
{
    if (s_nvs_opened && s_nvs_handle != 0) return ESP_OK;

    esp_err_t ret = nvs_flash_init_partition(SAVE_NVS_PART);
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        (void)nvs_flash_erase_partition(SAVE_NVS_PART);
        ret = nvs_flash_init_partition(SAVE_NVS_PART);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG_SAVE, "nvs_flash_init_partition(%s) failed: %s", SAVE_NVS_PART, esp_err_to_name(ret));
        return ret;
    }
    ret = nvs_open_from_partition(SAVE_NVS_PART, SAVE_NVS_NS, NVS_READWRITE, &s_nvs_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG_SAVE, "nvs_open_from_partition failed: %s", esp_err_to_name(ret));
        return ret;
    }
    s_nvs_opened = true;
    return ESP_OK;
}

/*******************************************************************************************************
*    函 数 名: save_init_function
*    功能说明: save_init_function（业务接口实现）
*    形    参: 无
*    返 回 值: void
*******************************************************************************************************/
void save_init_function(void)
{
    save_lock();
    (void)save_nvs_open_locked();
    save_unlock();
}

/*******************************************************************************************************
*    函 数 名: save_blob_write
*    功能说明: save_blob_write（业务接口实现）
*    形    参: key、data、len
*    返 回 值: static int8_t
*******************************************************************************************************/
static int8_t save_blob_write(const char *key, const void *data, size_t len)
{
    save_lock();
    esp_err_t ret = save_nvs_open_locked();
    if (ret == ESP_OK) ret = nvs_set_blob(s_nvs_handle, key, data, len);
    if (ret == ESP_OK) ret = nvs_commit(s_nvs_handle);
    save_unlock();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG_SAVE, "write %s failed: %s", key, esp_err_to_name(ret));
        return -1;
    }
    return 0;
}

/*******************************************************************************************************
*    函 数 名: save_blob_read
*    功能说明: save_blob_read（业务接口实现）
*    形    参: key、data、expected_len
*    返 回 值: static int8_t
*******************************************************************************************************/
static int8_t save_blob_read(const char *key, void *data, size_t expected_len)
{
    size_t len = expected_len;
    save_lock();
    esp_err_t ret = save_nvs_open_locked();
    if (ret == ESP_OK) ret = nvs_get_blob(s_nvs_handle, key, data, &len);
    save_unlock();
    if (ret != ESP_OK || len != expected_len) return -1;
    return 0;
}

/* 读不到或长度变化时写默认值并返回 -1（与参考行为一致） */
#define SAVE_IMPL_BLOB(func_name, key, type, default_fn)                              \
    int8_t func_name(type *param)                                                     \
    {                                                                                 \
        if (param == NULL) return -1;                                                 \
        if (save_blob_read(key, param, sizeof(type)) == 0) return 0;                   \
        default_fn(param);                                                            \
        (void)save_blob_write(key, param, sizeof(type));                               \
        return -1;                                                                    \
    }                                                                                 \
    int8_t func_name##_store(type *param)                                             \
    {                                                                                 \
        if (param == NULL) return -1;                                                 \
        return save_blob_write(key, param, sizeof(type));                             \
    }

/*******************************************************************************************************
*    函 数 名: save_read_default_local_network
*    功能说明: save_read_default_local_network（业务接口实现）
*    形    参: local
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_local_network(struct local_ip_t *local)
{
    uint8_t mac[6] = {0};
    memset(local, 0, sizeof(*local));
    esp_efuse_mac_get_default(mac);
    local->mac[0] = (uint8_t)((mac[0] | 0x02U) & 0xFEU);
    local->mac[1] = mac[1];
    local->mac[2] = mac[3];
    local->mac[3] = mac[4];
    local->mac[4] = mac[5];
    local->mac[5] = mac[2];

    local->ip[0] = DEFALUT_LOCAL_IP0;
    local->ip[1] = DEFALUT_LOCAL_IP1;
    local->ip[2] = DEFALUT_LOCAL_IP2;
    local->ip[3] = DEFALUT_LOCAL_IP3;

    local->netmask[0] = DEFALUT_NETMASK0;
    local->netmask[1] = DEFALUT_NETMASK1;
    local->netmask[2] = DEFALUT_NETMASK2;
    local->netmask[3] = DEFALUT_NETMASK3;

    local->gateway[0] = DEFALUT_GATEWAY0;
    local->gateway[1] = DEFALUT_GATEWAY1;
    local->gateway[2] = DEFALUT_GATEWAY2;
    local->gateway[3] = DEFALUT_GATEWAY3;

    local->dns[0] = DEFALUT_DNS0;
    local->dns[1] = DEFALUT_DNS1;
    local->dns[2] = DEFALUT_DNS2;
    local->dns[3] = DEFALUT_DNS3;
    local->server_mode = DEFALUT_SERVERMODE;

    local->multicast_ip[0] = DEFALUT_MULTICAST_IP0;
    local->multicast_ip[1] = DEFALUT_MULTICAST_IP1;
    local->multicast_ip[2] = DEFALUT_MULTICAST_IP2;
    local->multicast_ip[3] = DEFALUT_MULTICAST_IP3;
    local->multicast_port = DEFALUT_MULTICAST_PORT;
    local->search_mode = DEFALUT_IPC_DET_TYPE;
}

/*******************************************************************************************************
*    函 数 名: save_read_default_remote_ip
*    功能说明: save_read_default_remote_ip（业务接口实现）
*    形    参: remote
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_remote_ip(struct remote_ip *remote)
{
    memset(remote, 0, sizeof(*remote));
    strcpy((char *)remote->outside_iporname, DEFALUT_LWIP_PLATFORM_URL);
    remote->outside_port = DEFALUT_LWIP_PLATFORM_PORT;
    strcpy((char *)remote->inside_iporname, DEFALUT_GSM_PLATFORM_URL);
    remote->inside_port = DEFALUT_GSM_PLATFORM_PORT;
}

/*******************************************************************************************************
*    函 数 名: save_read_default_device_paramter_function
*    功能说明: save_read_default_device_paramter_function（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_device_paramter_function(struct device_param *param)
{
    uint32_t id = 0;

    memset(param, 0, sizeof(*param));
    /* 与参考工程一致：设备 ID 优先取已保存的值，空/非法时回退出厂默认 ID 并持久化，恢复出厂不丢失 */
    save_lock();
    if (save_nvs_open_locked() == ESP_OK) {
        esp_err_t ret = nvs_get_u32(s_nvs_handle, "dev_id", &id);
        if (ret != ESP_OK || id == 0 || id >= 0xFFFFFU) {
            id = DEFALUT_DEVICE_ID;
            (void)nvs_set_u32(s_nvs_handle, "dev_id", id);
            (void)nvs_commit(s_nvs_handle);
        }
    } else {
        id = DEFALUT_DEVICE_ID;
    }
    save_unlock();
    param->id.i = id;
    /* 参考工程默认设备名称为空，不预填 HARD_NO_STR */
    snprintf((char *)param->password, sizeof(param->password), "%s", DEFALUT_PASSWORD);
    param->default_password = 1;
}

/*******************************************************************************************************
*    函 数 名: save_read_default_com_param_function
*    功能说明: save_read_default_com_param_function（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_com_param_function(com_param_t *param)
{
    param->heart = DEFALUT_HEART;
    param->report = DEFALUT_REPORT;
    param->ping = DEFALUT_PING;
    param->dev_ping = DEFALUT_DEV_PING;
    param->onvif_time = DEFALUT_ONVIF_TIME;
}

/*******************************************************************************************************
*    函 数 名: save_read_default_carema_parameter
*    功能说明: save_read_default_carema_parameter（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_carema_parameter(carema_t *param)
{
    memset(param, 0, sizeof(*param));
    for (int i = 0; i < 6; i++) param->port[i] = 80;
}

/*******************************************************************************************************
*    函 数 名: save_read_default_threshold_parameter
*    功能说明: save_read_default_threshold_parameter（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_threshold_parameter(struct threshold_params *param)
{
    memset(param, 0, sizeof(*param));
    param->volt_max = DEFALUT_VOLT_MAX;
    param->volt_min = DEFALUT_VOLT_MIN;
    param->current = DEFALUT_CURRENT_MAX;
    param->angle = DEFAULT_ANGLE;
    param->humi_high = DEFALUT_HUMI_HIGH;
    param->humi_low = DEFAULT_HUMI_LOW;
    param->temp_high = DEFALUT_TEMP_HIGH;
    param->temp_low = DEFALUT_TEMP_LOW;
    param->door_open_time = DEFALUT_DOOR_OPEN_TIME;
    param->door_close_time = DEFALUT_DOOR_CLOSE_TIME;
    /* 与参考一致：light_open_time/light_close_time 不设默认值，保持 0 */
    param->miu = DEFAULT_MIU;
    param->net_reload = 0;
    param->net_retime = 0;
    param->net_delay_time = DEFALUT_NETWORK_DELAY;
    param->dc_volt_max = 0;
    param->dc_volt_min = 0;
    param->dc_volt_off = 0;
}

/*******************************************************************************************************
*    函 数 名: save_read_default_backups
*    功能说明: save_read_default_backups（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_backups(sys_backups_t *param)
{
    memset(param, 0, sizeof(*param));
    strcpy((char *)param->remote.outside_iporname, DEFALUT_LWIP_PLATFORM_URL);
    param->remote.outside_port = DEFALUT_LWIP_PLATFORM_PORT;
    strcpy((char *)param->remote.inside_iporname, DEFALUT_GSM_PLATFORM_URL);
    param->remote.inside_port = DEFALUT_GSM_PLATFORM_PORT;
    param->config_flag = 0;
}

/*******************************************************************************************************
*    函 数 名: save_read_default_http_ota
*    功能说明: save_read_default_http_ota（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_http_ota(struct update_addr *param)
{
    memset(param, 0, sizeof(*param));
    param->ip[0] = DEFALUT_OTA_IP0;
    param->ip[1] = DEFALUT_OTA_IP1;
    param->ip[2] = DEFALUT_OTA_IP2;
    param->ip[3] = DEFALUT_OTA_IP3;
    param->port = DEFALUT_OTA_PORT;
}

/*******************************************************************************************************
*    函 数 名: save_read_default_http_upload
*    功能说明: save_read_default_http_upload（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_http_upload(struct upload_addr *param)
{
    memset(param, 0, sizeof(*param));
    param->ip[0] = DEFALUT_UPLOAD_IP0;
    param->ip[1] = DEFALUT_UPLOAD_IP1;
    param->ip[2] = DEFALUT_UPLOAD_IP2;
    param->ip[3] = DEFALUT_UPLOAD_IP3;
    param->port = DEFALUT_UPLOAD_PORT;
}

/*******************************************************************************************************
*    函 数 名: save_read_default_electricity
*    功能说明: save_read_default_electricity（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_electricity(electricity_t *param)
{
    memset(param, 0, sizeof(*param));
}

/*******************************************************************************************************
*    函 数 名: save_read_default_snmp_oid_parameter
*    功能说明: save_read_default_snmp_oid_parameter（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_snmp_oid_parameter(snmp_oid_t *param)
{
    memset(param, 0, sizeof(*param));
}

/*******************************************************************************************************
*    函 数 名: save_read_default_rs485_param_function
*    功能说明: save_read_default_rs485_param_function（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_rs485_param_function(rs485_config_t *param)
{
    param->baudrate = DEFALUT_RS485_BAUDRATE;
    param->data_bits = DEFALUT_RS485_WORD_BITS;
    param->parity = DEFALUT_RS485_PARITY_BITS;
    param->stop_bits = DEFALUT_RS485_STOP_BITS;
}

/*******************************************************************************************************
*    函 数 名: save_read_token_32
*    功能说明: save_read_token_32（业务接口实现）
*    形    参: token
*    返 回 值: static void
*******************************************************************************************************/
static void save_read_token_32(char token[32])
{
    memset(token, 0, 32);
    if (save_blob_read(TUN_TOKEN_KEY, token, 32) != 0 ||
        token[0] < 0x20 || token[0] >= 0x7F) {
        memset(token, 0, 32);
        strncpy(token, DEFALUT_TUNNEL_TOKEN, 31);
        (void)save_blob_write(TUN_TOKEN_KEY, token, 32);
    }
    token[31] = '\0';
}

/*******************************************************************************************************
*    函 数 名: save_read_default_tunnel_param_function
*    功能说明: save_read_default_tunnel_param_function（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_read_default_tunnel_param_function(tunnel_param_t *param)
{
    memset(param, 0, sizeof(*param));
    param->enable = DEFALUT_TUNNEL_ENABLE;
    strncpy(param->host, DEFALUT_TUNNEL_HOST, sizeof(param->host) - 1);
    param->port = DEFALUT_TUNNEL_PORT;
    save_read_token_32(param->token);
    param->mode = 0;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_local_network
*    功能说明: save_stroage_local_network（业务接口实现）
*    形    参: local
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_local_network(struct local_ip_t *local)
{
    return save_blob_write("local", local, sizeof(*local));
}
/*******************************************************************************************************
*    函 数 名: save_read_local_network
*    功能说明: save_read_local_network（业务接口实现）
*    形    参: local
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_local_network(struct local_ip_t *local)
{
    if (save_blob_read("local", local, sizeof(*local)) == 0) return 0;
    save_read_default_local_network(local);
    (void)save_blob_write("local", local, sizeof(*local));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_remote_ip_function
*    功能说明: save_stroage_remote_ip_function（业务接口实现）
*    形    参: remote
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_remote_ip_function(struct remote_ip *remote)
{
    return save_blob_write("remote", remote, sizeof(*remote));
}
/*******************************************************************************************************
*    函 数 名: save_read_remote_ip_function
*    功能说明: save_read_remote_ip_function（业务接口实现）
*    形    参: remote
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_remote_ip_function(struct remote_ip *remote)
{
    if (save_blob_read("remote", remote, sizeof(*remote)) == 0) return 0;
    save_read_default_remote_ip(remote);
    (void)save_blob_write("remote", remote, sizeof(*remote));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_storage_device_parameter_function
*    功能说明: save_storage_device_parameter_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_storage_device_parameter_function(struct device_param *param)
{
    return save_blob_write("device", param, sizeof(*param));
}
/*******************************************************************************************************
*    函 数 名: save_read_device_paramter_function
*    功能说明: save_read_device_paramter_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_device_paramter_function(struct device_param *param)
{
    if (save_blob_read("device", param, sizeof(*param)) == 0) return 0;
    save_read_default_device_paramter_function(param);
    (void)save_blob_write("device", param, sizeof(*param));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_com_param_function
*    功能说明: save_stroage_com_param_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_com_param_function(com_param_t *param)
{
    return save_blob_write("comp", param, sizeof(*param));
}
/*******************************************************************************************************
*    函 数 名: save_read_com_param_function
*    功能说明: save_read_com_param_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_com_param_function(com_param_t *param)
{
    if (save_blob_read("comp", param, sizeof(*param)) == 0) return 0;
    save_read_default_com_param_function(param);
    (void)save_blob_write("comp", param, sizeof(*param));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_update_addr
*    功能说明: save_stroage_update_addr（业务接口实现）
*    形    参: ip、port
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_update_addr(uint8_t *ip, uint32_t port)
{
    struct update_addr u = {0};
    if (ip != NULL) memcpy(u.ip, ip, 4);
    u.port = port;
    return save_blob_write("ota_addr", &u, sizeof(u));
}
/*******************************************************************************************************
*    函 数 名: save_read_update_addr
*    功能说明: save_read_update_addr（业务接口实现）
*    形    参: ip、port
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_update_addr(uint8_t *ip, uint32_t *port)
{
    struct update_addr u = {0};
    if (save_blob_read("ota_addr", &u, sizeof(u)) != 0) {
        save_read_default_http_ota(&u);
        (void)save_blob_write("ota_addr", &u, sizeof(u));
        if (ip) memcpy(ip, u.ip, 4);
        if (port) *port = u.port;
        return -1;
    }
    if (ip) memcpy(ip, u.ip, 4);
    if (port) *port = u.port;
    return 0;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_carema_parameter
*    功能说明: save_stroage_carema_parameter（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_carema_parameter(carema_t *param)
{
    return save_blob_write("carema", param, sizeof(*param));
}
/*******************************************************************************************************
*    函 数 名: save_read_carema_parameter
*    功能说明: save_read_carema_parameter（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_carema_parameter(carema_t *param)
{
    if (save_blob_read("carema", param, sizeof(*param)) == 0) return 0;
    save_read_default_carema_parameter(param);
    (void)save_blob_write("carema", param, sizeof(*param));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_threshold_parameter
*    功能说明: save_stroage_threshold_parameter（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_threshold_parameter(struct threshold_params *param)
{
    return save_blob_write("thresh", param, sizeof(*param));
}
/*******************************************************************************************************
*    函 数 名: save_read_threshold_parameter
*    功能说明: save_read_threshold_parameter（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_threshold_parameter(struct threshold_params *param)
{
    if (save_blob_read("thresh", param, sizeof(*param)) == 0) return 0;
    save_read_default_threshold_parameter(param);
    (void)save_blob_write("thresh", param, sizeof(*param));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_backups_function
*    功能说明: save_stroage_backups_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_backups_function(sys_backups_t *param)
{
    return save_blob_write("backups", param, sizeof(*param));
}
/*******************************************************************************************************
*    函 数 名: save_read_backups_function
*    功能说明: save_read_backups_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_backups_function(sys_backups_t *param)
{
    if (save_blob_read("backups", param, sizeof(*param)) == 0) return 0;
    save_read_default_backups(param);
    (void)save_blob_write("backups", param, sizeof(*param));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_http_ota_function
*    功能说明: save_stroage_http_ota_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_http_ota_function(struct update_addr *param)
{
    return save_blob_write("ota_addr", param, sizeof(*param));
}
/*******************************************************************************************************
*    函 数 名: save_read_http_ota_function
*    功能说明: save_read_http_ota_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_http_ota_function(struct update_addr *param)
{
    if (save_blob_read("ota_addr", param, sizeof(*param)) == 0) return 0;
    save_read_default_http_ota(param);
    (void)save_blob_write("ota_addr", param, sizeof(*param));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_http_upload_function
*    功能说明: save_stroage_http_upload_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_http_upload_function(struct upload_addr *param)
{
    return save_blob_write("upl_addr", param, sizeof(*param));
}
/*******************************************************************************************************
*    函 数 名: save_read_http_upload_function
*    功能说明: save_read_http_upload_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_http_upload_function(struct upload_addr *param)
{
    if (save_blob_read("upl_addr", param, sizeof(*param)) == 0) return 0;
    save_read_default_http_upload(param);
    (void)save_blob_write("upl_addr", param, sizeof(*param));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_electricity_function
*    功能说明: save_stroage_electricity_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_electricity_function(electricity_t *param)
{
    return save_blob_write("elec", param, sizeof(*param));
}
/*******************************************************************************************************
*    函 数 名: save_read_electricity_function
*    功能说明: save_read_electricity_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_electricity_function(electricity_t *param)
{
    if (save_blob_read("elec", param, sizeof(*param)) == 0) return 0;
    save_read_default_electricity(param);
    (void)save_blob_write("elec", param, sizeof(*param));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_snmp_oid_parameter
*    功能说明: save_stroage_snmp_oid_parameter（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_snmp_oid_parameter(snmp_oid_t *param)
{
    return save_blob_write("snmp", param, sizeof(*param));
}
/*******************************************************************************************************
*    函 数 名: save_read_snmp_oid_parameter
*    功能说明: save_read_snmp_oid_parameter（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_snmp_oid_parameter(snmp_oid_t *param)
{
    if (save_blob_read("snmp", param, sizeof(*param)) == 0) return 0;
    save_read_default_snmp_oid_parameter(param);
    (void)save_blob_write("snmp", param, sizeof(*param));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_rs485_param_function
*    功能说明: save_stroage_rs485_param_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_rs485_param_function(rs485_config_t *param)
{
    return save_blob_write("rs485", param, sizeof(*param));
}
/*******************************************************************************************************
*    函 数 名: save_read_rs485_param_function
*    功能说明: save_read_rs485_param_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_rs485_param_function(rs485_config_t *param)
{
    if (save_blob_read("rs485", param, sizeof(*param)) == 0) return 0;
    save_read_default_rs485_param_function(param);
    (void)save_blob_write("rs485", param, sizeof(*param));
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_stroage_tunnel_param_function
*    功能说明: save_stroage_tunnel_param_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_stroage_tunnel_param_function(tunnel_param_t *param)
{
    if (param == NULL) return -1;
    char tok[32] = {0};
    memcpy(tok, param->token, strnlen(param->token, sizeof(tok) - 1u));
    (void)save_blob_write(TUN_TOKEN_KEY, tok, 32);
    return save_blob_write("tunnel", param, sizeof(*param));
}
/*******************************************************************************************************
*    函 数 名: save_read_tunnel_param_function
*    功能说明: save_read_tunnel_param_function（业务接口实现）
*    形    参: param
*    返 回 值: int8_t
*******************************************************************************************************/
int8_t save_read_tunnel_param_function(tunnel_param_t *param)
{
    if (save_blob_read("tunnel", param, sizeof(*param)) == 0) {
        /* token 独立持久化，防止单独更新 tunnel 结构时丢失 */
        save_read_token_32(param->token);
        return 0;
    }
    save_read_default_tunnel_param_function(param);
    (void)save_stroage_tunnel_param_function(param);
    return -1;
}

/*******************************************************************************************************
*    函 数 名: save_clear_file_function
*    功能说明: save_clear_file_function（业务接口实现）
*    形    参: mode
*    返 回 值: void
*******************************************************************************************************/
void save_clear_file_function(uint8_t mode)
{
    char saved_token[32] = {0};
    uint32_t saved_id = 0;
    bool has_id = false;
    if (mode == 0) {
        save_read_token_32(saved_token);
        save_lock();
        if (save_nvs_open_locked() == ESP_OK) {
            /* 参考工程设备 ID 存于内部 FLASH，不随恢复出厂清除，NVS 实现中需单独保留 */
            has_id = (nvs_get_u32(s_nvs_handle, "dev_id", &saved_id) == ESP_OK);
            (void)nvs_erase_all(s_nvs_handle);
            if (has_id) (void)nvs_set_u32(s_nvs_handle, "dev_id", saved_id);
            (void)nvs_commit(s_nvs_handle);
        }
        save_unlock();
        (void)save_blob_write(TUN_TOKEN_KEY, saved_token, 32);
    }
}

/* 供 update.c 读写的 boot_ota 持久化接口 */
void save_boot_ota_read_raw(struct BOOT_UPDATE_PARAM *param)
{
    memset(param, 0, sizeof(*param));
    (void)save_blob_read(BOOT_OTA_KEY, param, sizeof(*param));
}

/*******************************************************************************************************
*    函 数 名: save_boot_ota_write_raw
*    功能说明: save_boot_ota_write_raw（业务接口实现）
*    形    参: param
*    返 回 值: void
*******************************************************************************************************/
void save_boot_ota_write_raw(const struct BOOT_UPDATE_PARAM *param)
{
    if (param) (void)save_blob_write(BOOT_OTA_KEY, param, sizeof(*param));
}

/*******************************************************************************************************
*    函 数 名: save_read_sim_pref_function
*    功能说明: 读取 4G SIM 首选卡槽（NVS 无有效值或值非法时返回 -1 自动）
*    形    参: pref : 输出首选卡槽（-1=自动：SIM1 优先回退 SIM2，0=SIM1 外置插卡，1=SIM2 贴片卡）
*    返 回 值: void
*******************************************************************************************************/
void save_read_sim_pref_function(int8_t *pref)
{
    int8_t v = -1;
    if (pref == NULL) return;
    if (save_blob_read(SIM_PREF_KEY, &v, 1) != 0 || (v != 0 && v != 1)) {
        v = -1;
    }
    *pref = v;
}

/*******************************************************************************************************
*    函 数 名: save_write_sim_pref_function
*    功能说明: 保存 4G SIM 首选卡槽到 NVS
*    形    参: pref : 首选卡槽（-1=自动，0=SIM1 外置插卡，1=SIM2 贴片卡）
*    返 回 值: 0 成功，-1 失败
*******************************************************************************************************/
int8_t save_write_sim_pref_function(int8_t pref)
{
    return save_blob_write(SIM_PREF_KEY, &pref, 1);
}
/******************************************  (END OF FILE) **********************************************/
