#include "zigbee_stack.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "esp_zigbee.h"
#include "ezbee/zha.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "rcp_update.h"
#include "sdkconfig.h"

static const char *TAG = "zigbee";

// Pairings live apart from NightMare's settings, so erasing one keeps the other.
#define STORAGE_PARTITION "zb_store"
#define GATEWAY_ENDPOINT 1
#define STACK_SIZE 8192
#define TASK_PRIORITY 5
#define RETRY_MS 1000

static const zigbee_events_t *s_events;
static atomic_bool s_ready;

static void retry(void *mode)
{
    ezb_bdb_start_top_level_commissioning((uint8_t)(uintptr_t)mode);
}

static void retry_task(void *mode)
{
    vTaskDelay(pdMS_TO_TICKS(RETRY_MS));
    esp_zigbee_task_queue_post(retry, mode);
    vTaskDelete(NULL);
}

static void retry_later(uint8_t mode)
{
    if (xTaskCreate(retry_task, "zb_retry", 2048, (void *)(uintptr_t)mode, TASK_PRIORITY, NULL) != pdPASS)
        ESP_LOGE(TAG, "no memory to retry");
}

static bool on_signal(const ezb_app_signal_t *signal)
{
    const ezb_app_signal_type_t type = ezb_app_signal_get_type(signal);
    const void *params = ezb_app_signal_get_params(signal);
    switch (type)
    {
    case EZB_ZDO_SIGNAL_SKIP_STARTUP:
        ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_INITIALIZATION);
        break;
    case EZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case EZB_BDB_SIGNAL_DEVICE_REBOOT:
        if (*(const ezb_bdb_comm_status_t *)params != EZB_BDB_STATUS_SUCCESS)
            retry_later(EZB_BDB_MODE_INITIALIZATION);
        else if (ezb_bdb_is_factory_new())
            ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_FORMATION);
        else
        {
            // Restored. The network stays closed until someone opens it.
            s_ready = true;
            ESP_LOGW(TAG, "network restored on channel %d", ezb_nwk_get_current_channel());
        }
        break;
    case EZB_BDB_SIGNAL_FORMATION:
        if (*(const ezb_bdb_comm_status_t *)params != EZB_BDB_STATUS_SUCCESS)
            retry_later(EZB_BDB_MODE_NETWORK_FORMATION);
        else
        {
            s_ready = true;
            ESP_LOGW(TAG, "network formed on channel %d, PAN 0x%04x", ezb_nwk_get_current_channel(),
                     ezb_nwk_get_panid());
        }
        break;
    case EZB_ZDO_SIGNAL_DEVICE_ANNCE:
    {
        const ezb_zdo_signal_device_annce_params_t *device = params;
        s_events->seen((const uint8_t *)&device->device_addr);
        break;
    }
    case EZB_ZDO_SIGNAL_LEAVE_INDICATION:
    {
        const ezb_zdo_signal_leave_indication_params_t *device = params;
        s_events->left((const uint8_t *)&device->device_addr);
        break;
    }
    default:
        break;
    }
    return true;
}

// Booleans, enums, bitmaps and integers up to 32 bits. The rest is not mapped.
static bool to_integer(uint8_t type, const void *value, int64_t *out)
{
    const uint8_t *bytes = value;
    size_t size;
    bool isSigned = false;
    if (type == 0x10) // boolean
        size = 1;
    else if (type >= 0x18 && type <= 0x1B) // bitmap 8..32
        size = type - 0x18 + 1;
    else if (type >= 0x20 && type <= 0x23) // unsigned 8..32
        size = type - 0x20 + 1;
    else if (type >= 0x28 && type <= 0x2B) // signed 8..32
    {
        size = type - 0x28 + 1;
        isSigned = true;
    }
    else if (type == 0x30 || type == 0x31) // enum 8, 16
        size = type - 0x30 + 1;
    else
        return false;

    int64_t raw = 0;
    for (size_t i = 0; i < size; ++i)
        raw |= (int64_t)bytes[i] << (8 * i);
    if (isSigned && (raw & ((int64_t)1 << (8 * size - 1))))
        raw -= (int64_t)1 << (8 * size);
    *out = raw;
    return true;
}

static bool ieee_of(uint16_t short_address, ezb_extaddr_t *ieee)
{
    return ezb_address_extended_by_short(short_address, ieee) == EZB_ERR_NONE;
}

// The device a message came from. False when it is not known.
static bool sender(const ezb_zcl_cmd_hdr_t *header, ezb_extaddr_t *ieee)
{
    return header != NULL && header->src_addr.addr_mode == EZB_ADDR_MODE_SHORT &&
           ieee_of(header->src_addr.u.short_addr, ieee);
}

static void deliver(const ezb_extaddr_t *ieee, uint8_t endpoint, uint16_t cluster, uint16_t attribute, uint8_t type,
                    const void *value)
{
    int64_t raw;
    if (value == NULL)
        return;
    if (type == EZB_ZCL_ATTR_TYPE_STRING)
    {
        const uint8_t *text = value; // its length, then the characters
        if (text[0] != 0xFF)
            s_events->text(ieee->u8, cluster, attribute, (const char *)text + 1, text[0]);
    }
    else if (to_integer(type, value, &raw))
        s_events->report(ieee->u8, endpoint, cluster, attribute, raw);
}

static void on_zcl(ezb_zcl_core_action_callback_id_t id, void *message)
{
    ezb_extaddr_t ieee;
    switch (id)
    {
    case EZB_ZCL_CORE_REPORT_ATTR_CB_ID:
    {
        const ezb_zcl_cmd_report_attr_message_t *report = message;
        if (sender(report->in.header, &ieee))
            for (const ezb_zcl_report_attr_variable_t *v = report->in.variables; v != NULL; v = v->next)
                deliver(&ieee, report->in.header->src_ep, report->info.cluster_id, v->attr_id, v->attr_type,
                        v->attr_value);
        break;
    }
    case EZB_ZCL_CORE_READ_ATTR_RSP_CB_ID:
    {
        const ezb_zcl_cmd_read_attr_rsp_message_t *answer = message;
        if (sender(answer->in.header, &ieee))
            for (const ezb_zcl_read_attr_rsp_variable_t *v = answer->in.variables; v != NULL; v = v->next)
                if (v->status == EZB_ZCL_STATUS_SUCCESS)
                    deliver(&ieee, answer->in.header->src_ep, answer->info.cluster_id, v->attr_id, v->attr_type,
                            v->attr_value);
        break;
    }
    case EZB_ZCL_CORE_IAS_ZONE_STATUS_CHANGE_NOTIF_CB_ID:
    {
        const ezb_zcl_ias_zone_status_change_notif_message_t *change = message;
        if (sender(change->in.header, &ieee))
            s_events->report(ieee.u8, change->in.header->src_ep, EZB_ZCL_CLUSTER_ID_IAS_ZONE, 0x0002,
                             change->in.payload.zone_status);
        break;
    }
    case EZB_ZCL_CORE_IAS_ZONE_ENROLL_CB_ID:
    {
        const ezb_zcl_ias_zone_enroll_req_message_t *request = message;
        if (request->in.header == NULL)
            break;
        const ezb_zcl_ias_zone_enroll_rsp_cmd_t answer = {
            .cmd_ctrl = {.dst_addr = request->in.header->src_addr,
                         .dst_ep = request->in.header->src_ep,
                         .src_ep = GATEWAY_ENDPOINT},
            .payload = {.enroll_rsp_code = 0, .zone_id = 0},
        };
        ezb_zcl_ias_zone_enroll_cmd_resp(&answer);
        break;
    }
    default:
        break;
    }
}

// --- Interview -------------------------------------------------------------------

typedef struct
{
    ezb_extaddr_t ieee;
    uint8_t pending; // descriptors not answered yet
    bool complete;
} interview_t;

static void on_descriptor(const ezb_zdo_simple_desc_req_result_t *result, void *context)
{
    interview_t *interview = context;
    if (result->error == EZB_ERR_NONE && result->rsp != NULL && result->rsp->status == 0)
    {
        const ezb_af_simple_desc_t *d = &result->rsp->desc;
        s_events->endpoint(interview->ieee.u8, d->ep_id, d->app_device_id, d->app_cluster_list,
                           d->app_input_cluster_count);
    }
    else
        interview->complete = false;
    if (--interview->pending == 0)
    {
        s_events->interviewed(interview->ieee.u8, interview->complete);
        free(interview);
    }
}

static void on_endpoints(const ezb_zdo_active_ep_req_result_t *result, void *context)
{
    interview_t *interview = context;
    // Counted before the first request, so an early answer cannot free it.
    interview->pending = 1;
    interview->complete = result->error == EZB_ERR_NONE && result->rsp != NULL && result->rsp->status == 0;
    for (uint8_t i = 0; interview->complete && i < result->rsp->active_ep_count; ++i)
    {
        ezb_zdo_simple_desc_req_t request = {
            .dst_nwk_addr = result->rsp->nwk_addr_of_interest,
            .field = {.nwk_addr_of_interest = result->rsp->nwk_addr_of_interest,
                      .endpoint = result->rsp->active_ep_list[i]},
            .cb = on_descriptor,
            .user_ctx = interview,
        };
        ++interview->pending;
        if (ezb_zdo_simple_desc_req(&request) != EZB_ERR_NONE)
        {
            --interview->pending;
            interview->complete = false;
        }
    }
    if (--interview->pending == 0)
    {
        s_events->interviewed(interview->ieee.u8, interview->complete && result->rsp->active_ep_count == 0);
        free(interview);
    }
}

static esp_err_t set_up(void)
{
    ezb_aps_secur_enable_distributed_security(false);
    ESP_RETURN_ON_FALSE(ezb_bdb_set_primary_channel_set(1UL << CONFIG_Z2N_ZIGBEE_CHANNEL) == EZB_ERR_NONE, ESP_FAIL,
                        TAG, "channel");
    ESP_RETURN_ON_FALSE(ezb_app_signal_add_handler(on_signal) == EZB_ERR_NONE, ESP_FAIL, TAG, "signals");

    ezb_af_device_desc_t device = ezb_af_create_device_desc();
    ezb_zha_custom_gateway_config_t gateway = EZB_ZHA_CUSTOM_GATEWAY_CONFIG();
    ezb_af_ep_desc_t endpoint = ezb_zha_create_custom_gateway(GATEWAY_ENDPOINT, &gateway);
    // What devices report is delivered only for clusters this endpoint has as a client.
    const ezb_zcl_cluster_desc_t clients[] = {
        ezb_zcl_power_config_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_CLIENT),
        ezb_zcl_on_off_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_CLIENT),
        ezb_zcl_level_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_CLIENT),
        ezb_zcl_temperature_measurement_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_CLIENT),
        ezb_zcl_rel_humidity_measurement_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_CLIENT),
        ezb_zcl_ias_zone_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_CLIENT),
        ezb_zcl_basic_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_CLIENT),
    };
    for (size_t i = 0; i < sizeof(clients) / sizeof(clients[0]); ++i)
        ESP_RETURN_ON_FALSE(ezb_af_endpoint_add_cluster_desc(endpoint, clients[i]) == EZB_ERR_NONE, ESP_FAIL, TAG,
                            "client cluster %u", (unsigned)i);
    ESP_RETURN_ON_FALSE(ezb_af_device_add_endpoint_desc(device, endpoint) == EZB_ERR_NONE, ESP_FAIL, TAG, "endpoint");
    ESP_RETURN_ON_FALSE(ezb_af_device_desc_register(device) == EZB_ERR_NONE, ESP_FAIL, TAG, "device");
    ezb_zcl_core_action_handler_register(on_zcl);
    return ESP_OK;
}

static void zigbee_task(void *arg)
{
    const esp_zigbee_config_t config = {
        .device_config = {
            .device_type = EZB_NWK_DEVICE_TYPE_COORDINATOR,
            .install_code_policy = false,
            .zczr_config = {.max_children = 32},
        },
        .platform_config = {
            .storage_partition_name = STORAGE_PARTITION,
            .radio_config = {
                .radio_mode = ESP_ZIGBEE_RADIO_MODE_UART_RCP,
                .radio_uart_config = {
                    .port = 1,
                    .uart_config = {
                        .baud_rate = 460800,
                        .data_bits = UART_DATA_8_BITS,
                        .parity = UART_PARITY_DISABLE,
                        .stop_bits = UART_STOP_BITS_1,
                        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
                        .source_clk = UART_SCLK_DEFAULT,
                    },
                    .rx_pin = CONFIG_DEFAULT_PIN_TO_RCP_TX,
                    .tx_pin = CONFIG_DEFAULT_PIN_TO_RCP_RX,
                },
            },
        },
    };
    if (rcp_update_begin() == ESP_OK && esp_zigbee_init(&config) == ESP_OK && rcp_update_check() == ESP_OK &&
        set_up() == ESP_OK && esp_zigbee_start(false) == ESP_OK)
        esp_zigbee_launch_mainloop(); // returns only when the stack stops
    ESP_LOGE(TAG, "the Zigbee stack is not running");
    s_ready = false;
    vTaskDelete(NULL);
}

bool zigbee_start(const zigbee_events_t *events)
{
    s_events = events;
    esp_err_t err = nvs_flash_init_partition(STORAGE_PARTITION);
    if (err != ESP_OK)
    {
        // Never erased automatically: that would unpair every device.
        ESP_LOGE(TAG, "partition " STORAGE_PARTITION ": %s", esp_err_to_name(err));
        return false;
    }
    return xTaskCreate(zigbee_task, "zigbee", STACK_SIZE, NULL, TASK_PRIORITY, NULL) == pdPASS;
}

bool zigbee_permit_join(uint8_t seconds)
{
    if (!s_ready || !esp_zigbee_lock_acquire(pdMS_TO_TICKS(1000)))
        return false;
    const ezb_err_t err = seconds != 0 ? ezb_bdb_open_network(seconds) : ezb_bdb_close_network();
    esp_zigbee_lock_release();
    return err == EZB_ERR_NONE;
}

bool zigbee_ready(void)
{
    return s_ready;
}

// --- Requests --------------------------------------------------------------------

// Takes the lock and finds the device. Release the lock only after a true.
static bool open_request(const uint8_t *ieee, ezb_extaddr_t *address, uint16_t *short_address)
{
    memcpy(address->u8, ieee, sizeof(address->u8));
    if (!s_ready || !esp_zigbee_lock_acquire(pdMS_TO_TICKS(1000)))
        return false;
    if (ezb_address_short_by_extended(address, short_address) == EZB_ERR_NONE)
        return true;
    esp_zigbee_lock_release();
    return false;
}

static void on_confirm(ezb_af_user_cnf_t *confirm, void *context)
{
    ezb_extaddr_t ieee;
    if (confirm->status != 0 && confirm->dst_addr.addr_mode == EZB_ADDR_MODE_SHORT &&
        ieee_of(confirm->dst_addr.u.short_addr, &ieee))
        s_events->no_answer(ieee.u8);
}

static ezb_address_t to_address(uint16_t short_address)
{
    ezb_address_t address = {.addr_mode = EZB_ADDR_MODE_SHORT};
    address.u.short_addr = short_address;
    return address;
}

static ezb_zcl_cmd_ctrl_t general(uint16_t to, uint8_t endpoint, uint16_t cluster)
{
    const ezb_zcl_cmd_ctrl_t control = {
        .dst_addr = to_address(to),
        .dst_ep = endpoint,
        .src_ep = GATEWAY_ENDPOINT,
        .cluster_id = cluster,
        .manuf_code = EZB_ZCL_STD_MANUF_CODE,
    };
    return control;
}

static ezb_zcl_cluster_cmd_ctrl_t command(uint16_t to, uint8_t endpoint)
{
    const ezb_zcl_cluster_cmd_ctrl_t control = {
        .dst_addr = to_address(to),
        .dst_ep = endpoint,
        .src_ep = GATEWAY_ENDPOINT,
        .cnf_ctx = {.cb = on_confirm},
    };
    return control;
}

bool zigbee_interview(const uint8_t *ieee)
{
    interview_t *interview = calloc(1, sizeof(*interview));
    uint16_t to;
    if (interview == NULL || !open_request(ieee, &interview->ieee, &to))
    {
        free(interview);
        return false;
    }
    ezb_zdo_active_ep_req_t request = {
        .dst_nwk_addr = to, .field = {.nwk_addr_of_interest = to}, .cb = on_endpoints, .user_ctx = interview};
    const bool sent = ezb_zdo_active_ep_req(&request) == EZB_ERR_NONE;
    esp_zigbee_lock_release();
    if (!sent)
        free(interview);
    return sent;
}

bool zigbee_read(const uint8_t *ieee, uint8_t endpoint, uint16_t cluster, uint16_t attribute)
{
    ezb_extaddr_t address;
    uint16_t to;
    if (!open_request(ieee, &address, &to))
        return false;
    const ezb_zcl_read_attr_cmd_t request = {.cmd_ctrl = general(to, endpoint, cluster),
                                             .payload = {.attr_number = 1, .attr_field = &attribute}};
    const bool sent = ezb_zcl_read_attr_cmd_req(&request) == EZB_ERR_NONE;
    esp_zigbee_lock_release();
    return sent;
}

static bool bind(const ezb_extaddr_t *device, uint16_t to, uint8_t endpoint, uint16_t cluster)
{
    ezb_zdo_bind_req_t request = {
        .dst_nwk_addr = to,
        .field = {.src_addr = *device,
                  .src_ep = endpoint,
                  .cluster_id = cluster,
                  .dst_addr_mode = 0x03,
                  .dst_ep = GATEWAY_ENDPOINT},
    };
    ezb_nwk_get_extended_address(&request.field.dst_addr.extended_addr);
    return ezb_zdo_bind_req(&request) == EZB_ERR_NONE;
}

bool zigbee_report(const uint8_t *ieee, uint8_t endpoint, uint16_t cluster, uint16_t attribute, uint8_t type,
                   uint16_t shortest, uint16_t longest, uint32_t change)
{
    ezb_extaddr_t address;
    uint16_t to;
    if (!open_request(ieee, &address, &to))
        return false;
    ezb_zcl_config_report_record_t record = {
        .direction = EZB_ZCL_REPORTING_SEND,
        .attr_id = attribute,
        .client = {.attr_type = type, .min_interval = shortest, .max_interval = longest},
    };
    record.client.reportable_change.u32 = change;
    const ezb_zcl_config_report_cmd_t request = {.cmd_ctrl = general(to, endpoint, cluster),
                                                 .payload = {.record_number = 1, .record_field = &record}};
    const bool sent = bind(&address, to, endpoint, cluster) && ezb_zcl_config_report_cmd_req(&request) == EZB_ERR_NONE;
    esp_zigbee_lock_release();
    return sent;
}

bool zigbee_enroll(const uint8_t *ieee, uint8_t endpoint)
{
    ezb_extaddr_t address, own;
    uint16_t to;
    if (!open_request(ieee, &address, &to))
        return false;
    // IAS_CIE_Address: who the zone reports to. It answers with an enroll request.
    ezb_nwk_get_extended_address(&own);
    ezb_zcl_attribute_t attribute = {
        .id = 0x0010, .data = {.type = EZB_ZCL_ATTR_TYPE_EUI64, .size = sizeof(own), .value = &own}};
    const ezb_zcl_write_attr_cmd_t request = {.cmd_ctrl = general(to, endpoint, EZB_ZCL_CLUSTER_ID_IAS_ZONE),
                                              .payload = {.attr_number = 1, .attr_field = &attribute}};
    const bool sent = ezb_zcl_write_attr_cmd_req(&request) == EZB_ERR_NONE;
    esp_zigbee_lock_release();
    return sent;
}

bool zigbee_on_off(const uint8_t *ieee, uint8_t endpoint, bool on)
{
    ezb_extaddr_t address;
    uint16_t to;
    if (!open_request(ieee, &address, &to))
        return false;
    const ezb_zcl_on_off_cmd_t request = {.cmd_ctrl = command(to, endpoint)};
    const bool sent = (on ? ezb_zcl_on_off_on_cmd_req(&request) : ezb_zcl_on_off_off_cmd_req(&request)) == EZB_ERR_NONE;
    esp_zigbee_lock_release();
    return sent;
}

bool zigbee_level(const uint8_t *ieee, uint8_t endpoint, uint8_t level)
{
    ezb_extaddr_t address;
    uint16_t to;
    if (!open_request(ieee, &address, &to))
        return false;
    const ezb_zcl_level_move_to_level_cmd_t request = {.cmd_ctrl = command(to, endpoint),
                                                       .payload = {.level = level, .transition_time = 0}};
    const bool sent = ezb_zcl_level_move_to_level_with_on_off_cmd_req(&request) == EZB_ERR_NONE;
    esp_zigbee_lock_release();
    return sent;
}

bool zigbee_remove(const uint8_t *ieee)
{
    ezb_extaddr_t address;
    uint16_t to;
    if (!open_request(ieee, &address, &to))
        return false;
    ezb_zdo_nwk_mgmt_leave_req_t request = {.dst_nwk_addr = to, .field = {.device_addr = address}};
    const bool sent = ezb_zdo_nwk_mgmt_leave_req(&request) == EZB_ERR_NONE;
    esp_zigbee_lock_release();
    return sent;
}
