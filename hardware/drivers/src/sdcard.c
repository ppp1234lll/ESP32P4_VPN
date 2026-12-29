/*
*********************************************************************************************************
*    模块名称: SD 卡驱动模块
*    功能说明: 卡座供电、插卡检测、SDMMC 挂载与 FAT 文件读写自检
*    修改记录:
*        V1.1    2026-12-26   --       移除 v6.1 才有的 voltage_stable_delay_us 字段，兼容 ESP-IDF v6.0，
*                                      改在 LDO 使能后延时 1ms 保证电压稳定
*        V1.2    2026-12-28   --       新增 sdcard_is_mounted() 与 sdcard_get_card_info()，供 Web SD存储页读取卡信息
*********************************************************************************************************
*/
#include "sdcard.h"
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include "driver/sdmmc_host.h"
#include "esp_check.h"
#include "esp_ldo_regulator.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdmmc_cmd.h"

static const char *TAG = "sdcard";
static sdmmc_card_t *s_card;

/*
*********************************************************************************************************
*    函 数 名: sdcard_io_init
*    功能说明: 固定 VDD_IO_5 为 3.3V，配置卡座断电和检测脚。RS485 共用该电源域，卸载时保持供电。
*    返 回 值: ESP_OK 或 ESP-IDF 错误码
*********************************************************************************************************
*/
static esp_err_t sdcard_io_init(void)
{
    static esp_ldo_channel_handle_t io_ldo;
    if (io_ldo == NULL)
    {
        const esp_ldo_channel_config_t ldo = {
            .chan_id = SDCARD_IO_LDO_CHANNEL,
            .voltage_mv = 3300,
        };
        ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo, &io_ldo), TAG, "LDO4 init failed");
        vTaskDelay(pdMS_TO_TICKS(1)); /* 替代 v6.1 的 voltage_stable_delay_us=200us，确保电源稳定 */
    }

    const gpio_config_t power = {
        .pin_bit_mask = 1ULL << SDCARD_PWRN_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    const gpio_config_t detect = {
        .pin_bit_mask = 1ULL << SDCARD_CD_GPIO,
        .mode = GPIO_MODE_INPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_set_level(SDCARD_PWRN_GPIO, 1), TAG, "Power off failed");
    ESP_RETURN_ON_ERROR(gpio_config(&power), TAG, "PWRn config failed");
    ESP_RETURN_ON_ERROR(gpio_config(&detect), TAG, "CD config failed");
    return ESP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: sdcard_is_inserted
*    功能说明: 读取卡座机械开关，插卡状态与文件系统挂载状态相互独立
*    返 回 值: true 已插卡，false 无卡
*********************************************************************************************************
*/
bool sdcard_is_inserted(void)
{
    return gpio_get_level(SDCARD_CD_GPIO) == 0;
}

/*
*********************************************************************************************************
*    函 数 名: sdcard_init
*    功能说明: 检测卡座、复位卡电源并挂载 FAT 文件系统，挂载失败不格式化
*    返 回 值: ESP_OK 已挂载，ESP_ERR_NOT_FOUND 无卡，其他为初始化或挂载错误
*********************************************************************************************************
*/
esp_err_t sdcard_init(void)
{
    if (s_card != NULL)
    {
        return sdcard_is_inserted() ? ESP_OK : ESP_ERR_NOT_FOUND;
    }

    ESP_RETURN_ON_ERROR(sdcard_io_init(), TAG, "SD IO init failed");
    vTaskDelay(pdMS_TO_TICKS(100));    // 复位时等待卡座电容放电及 CD 触点稳定
    if (!sdcard_is_inserted())
    {
        ESP_LOGI(TAG, "No SD card");
        return ESP_ERR_NOT_FOUND;
    }
    ESP_RETURN_ON_ERROR(gpio_set_level(SDCARD_PWRN_GPIO, 0), TAG, "Power on failed");
    vTaskDelay(pdMS_TO_TICKS(20));

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;     // 20 MHz，不切换至 1.8V UHS 模式

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;                             // P4 Slot 0 固定使用 GPIO39~44
    slot.cd = SDCARD_CD_GPIO;
    const esp_vfs_fat_mount_config_t mount = {
        .format_if_mount_failed = false,
        .max_files = 5,
    };
    esp_err_t ret = esp_vfs_fat_sdmmc_mount(SDCARD_MOUNT_POINT, &host, &slot, &mount, &s_card);
    if (ret != ESP_OK)
    {
        ESP_LOGE(TAG, "Mount failed: %s", esp_err_to_name(ret));
        ESP_ERROR_CHECK_WITHOUT_ABORT(gpio_set_level(SDCARD_PWRN_GPIO, 1));
        return ret;
    }

    ESP_LOGI(TAG, "Mounted at %s", SDCARD_MOUNT_POINT);
    sdmmc_card_print_info(stdout, s_card);
    return ESP_OK;
}

/*
*********************************************************************************************************
*    函 数 名: sdcard_deinit
*    功能说明: 停止文件访问并关闭所有文件后调用，卸载文件系统并断开 Q12
*    返 回 值: ESP_OK 或 ESP-IDF 错误码
*********************************************************************************************************
*/
esp_err_t sdcard_deinit(void)
{
    if (s_card == NULL)
    {
        return ESP_OK;
    }

    esp_err_t ret = esp_vfs_fat_sdcard_unmount(SDCARD_MOUNT_POINT, s_card);
    s_card = NULL;
    ESP_RETURN_ON_ERROR(gpio_set_level(SDCARD_PWRN_GPIO, 1), TAG, "Power off failed");
    return ret;
}

/*
*********************************************************************************************************
*    函 数 名: sdcard_test
*    功能说明: 独占创建临时文件，写入并关闭，重新打开校验后删除。已有同名文件不作改动。
*    返 回 值: ESP_OK 校验通过，ESP_ERR_INVALID_STATE 未挂载，ESP_FAIL 文件操作或校验失败
*********************************************************************************************************
*/
esp_err_t sdcard_test(void)
{
    static const char path[] = SDCARD_MOUNT_POINT "/SDTEST.TMP";
    static const char data[] = "ESP32-P4 SDMMC test\n";
    char buf[sizeof(data)];
    const size_t len = sizeof(data) - 1;

    if (s_card == NULL || !sdcard_is_inserted())
    {
        return ESP_ERR_INVALID_STATE;
    }

    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0)
    {
        ESP_LOGW(TAG, "Cannot create %s: %s", path, strerror(errno));
        return ESP_FAIL;
    }

    ssize_t written = write(fd, data, len);
    bool ok = close(fd) == 0 && written == (ssize_t)len;
    if (ok)
    {
        fd = open(path, O_RDONLY);
        ok = fd >= 0;
        if (ok)
        {
            ssize_t count = read(fd, buf, sizeof(buf));
            ok = close(fd) == 0 && count == (ssize_t)len && memcmp(buf, data, len) == 0;
        }
    }
    if (unlink(path) != 0)
    {
        ESP_LOGE(TAG, "Cannot remove %s: %s", path, strerror(errno));
        return ESP_FAIL;
    }
    ESP_RETURN_ON_FALSE(ok, ESP_FAIL, TAG, "Read/write test failed");
    ESP_LOGI(TAG, "Read/write test passed");
    return ESP_OK;
}
/*
*********************************************************************************************************
*    函 数 名: sdcard_is_mounted
*    功能说明: 查询 SD 卡是否已挂载文件系统（供 Web SD存储页判断）
*    返 回 值: true 已挂载，false 未挂载
*********************************************************************************************************
*/
bool sdcard_is_mounted(void)
{
    return (s_card != NULL);
}

/*
*********************************************************************************************************
*    函 数 名: sdcard_get_card_info
*    功能说明: 读取已挂载 SD 卡的 RCA、CID 厂商/序列号、容量与卡类型（纯 C 摘要结构，不暴露 sdmmc 类型）
*    形    参: info 输出结构体指针
*    返 回 值: ESP_OK 成功；ESP_ERR_INVALID_ARG 指针为空；ESP_ERR_INVALID_STATE 未挂载
*********************************************************************************************************
*/
esp_err_t sdcard_get_card_info(sdcard_card_info_t *info)
{
    if (info == NULL) return ESP_ERR_INVALID_ARG;
    if (s_card == NULL) return ESP_ERR_INVALID_STATE;

    memset(info, 0, sizeof(*info));
    info->rca = s_card->rca;
    info->mfg_id = (uint8_t)s_card->cid.mfg_id;
    info->serial = (uint32_t)s_card->cid.serial;
    memcpy(info->name, s_card->cid.name, 8);
    info->name[8] = '\0';
    uint64_t sectors = (uint64_t)((s_card->csd.capacity > 0) ? s_card->csd.capacity : 0);
    uint64_t sec_sz = (uint64_t)((s_card->csd.sector_size > 0) ? s_card->csd.sector_size : 512);
    info->capacity_bytes = sectors * sec_sz;
    info->is_mmc = s_card->is_mmc ? 1U : 0U;
    return ESP_OK;
}
/******************************************  (END OF FILE) **********************************************/
