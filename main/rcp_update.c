// Follows examples/zigbee_gateway/main/zigbee_rcp.c in esp-zigbee-sdk 2.1.1.
#include "rcp_update.h"

#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "esp_radio_spinel.h"
#include "esp_rcp_update.h"
#include "esp_spiffs.h"
#include "esp_system.h"
#include "esp_zigbee.h"
#include "sdkconfig.h"

static const char *TAG = "rcp";

static void update_and_restart(void)
{
    esp_zigbee_deinit(); // the UART has to be free
    if (esp_rcp_update() != ESP_OK)
        esp_rcp_mark_image_verified(false);
    esp_restart();
}

static void on_failure(void)
{
    ESP_LOGW(TAG, "the H2 stopped answering: resetting it");
    esp_rcp_reset();
}

static void on_fatal_failure(void)
{
    ESP_LOGE(TAG, "the H2 runs no usable radio firmware: flashing it");
    update_and_restart();
}

esp_err_t rcp_update_begin(void)
{
    const esp_vfs_spiffs_conf_t storage = {
        .base_path = "/" CONFIG_RCP_PARTITION_NAME,
        .partition_label = CONFIG_RCP_PARTITION_NAME,
        .max_files = 10,
        .format_if_mount_failed = false,
    };
    ESP_RETURN_ON_ERROR(esp_vfs_spiffs_register(&storage), TAG, "no " CONFIG_RCP_PARTITION_NAME " partition");

    // S3 pins on Espressif's Zigbee gateway board: see README.md.
    const esp_rcp_update_config_t config = {
        .rcp_type = RCP_TYPE_UART,
        .uart_rx_pin = CONFIG_DEFAULT_PIN_TO_RCP_TX,
        .uart_tx_pin = CONFIG_DEFAULT_PIN_TO_RCP_RX,
        .uart_port = 1,
        .uart_baudrate = 115200,
        .reset_pin = CONFIG_DEFAULT_PIN_TO_RCP_RESET,
        .boot_pin = CONFIG_DEFAULT_PIN_TO_RCP_BOOT,
        .update_baudrate = 460800,
        .firmware_dir = "/" CONFIG_RCP_PARTITION_NAME "/ot_rcp",
        .target_chip = ESP32H2_CHIP,
    };
    ESP_RETURN_ON_ERROR(esp_rcp_update_init(&config), TAG, "init");
    esp_radio_spinel_register_rcp_failure_handler(on_failure, ESP_RADIO_SPINEL_ZIGBEE);
    esp_radio_spinel_set_compatibility_error_callback(on_fatal_failure);
    esp_radio_spinel_set_coprocessor_reset_failure_callback(on_fatal_failure);
    return ESP_OK;
}

esp_err_t rcp_update_check(void)
{
    char running[80] = {0};
    char packed[80] = {0};
    ESP_RETURN_ON_ERROR(esp_radio_spinel_rcp_version_get(running, ESP_RADIO_SPINEL_ZIGBEE), TAG, "version");
    ESP_RETURN_ON_ERROR(esp_rcp_load_version_in_storage(packed, sizeof(packed)), TAG, "no packed firmware");
    if (strcmp(running, packed) != 0)
    {
        ESP_LOGW(TAG, "updating the H2 from %s to %s", running, packed);
        update_and_restart();
    }
    return esp_rcp_mark_image_verified(true);
}
