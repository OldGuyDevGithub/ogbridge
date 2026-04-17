/**
 * zigbee_driver.c  –  Zigbee router + WiFi tunnel bridge
 *
 * This device joins an EXISTING Zigbee network (coordinator not included).
 * It never forms its own network.  Once joined it:
 *   – forwards every received ZCL frame to the peer ESP via UDP
 *   – injects frames received from UDP into the local Zigbee network
 *
 * Join flow:
 *   SKIP_STARTUP → INITIALIZATION → FIRST_START → STEERING (scan + join)
 *   On reboot     → INITIALIZATION → REBOOT      → already on network, reconnect
 *   On join fail  → retry STEERING every 5 s
 */

#include "zigbee_driver.h"
#include "esp_zigbee_core.h"
#include "led_status.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include <string.h>
#include <stdlib.h>

static const char *TAG = "ZIGBEE";

#define MY_ENDPOINT      1
#define MY_PROFILE_ID    ESP_ZB_AF_HA_PROFILE_ID
#define MY_DEVICE_ID     ESP_ZB_HA_CUSTOM_ATTR_DEVICE_ID
#define MAX_INJECT_QUEUE 8
#define MAX_PAYLOAD      256

/* ------------------------------------------------------------------ */
/*  Inject queue (filled by UDP task, drained inside Zigbee scheduler) */
/* ------------------------------------------------------------------ */
typedef struct {
    uint16_t src_addr;
    uint8_t  src_ep;
    uint16_t dst_addr;
    uint8_t  dst_ep;
    uint16_t cluster_id;
    uint16_t profile_id;
    uint8_t  cmd_id;
    uint8_t  direction;
    uint16_t payload_len;
    uint8_t  payload[MAX_PAYLOAD];
} inject_frame_t;

static QueueHandle_t      s_inject_queue = NULL;
static zigbee_tunnel_cb_t s_tunnel_cb    = NULL;
static bool               s_joined       = false;

/* Set by any task, read+cleared inside the Zigbee scheduler only */
static volatile bool      s_do_join      = false;
static volatile bool      s_do_factory   = false;

/* ------------------------------------------------------------------ */
/*  Retry steering – called by the Zigbee scheduler on join failure    */
/* ------------------------------------------------------------------ */
static void retry_steering_cb(uint8_t param)
{
    (void)param;
    ESP_LOGI(TAG, "Retrying network join scan...");
    esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_NETWORK_STEERING);
}

/* ------------------------------------------------------------------ */
/*  Periodic drain: called inside the Zigbee scheduler every 50 ms    */
/* ------------------------------------------------------------------ */
static void drain_inject_queue(uint8_t param)
{
    (void)param;

    /* Factory reset requested – wipe Zigbee stored network data */
    if (s_do_factory) {
        s_do_factory = false;
        ESP_LOGW(TAG, "Zigbee factory reset – clearing stored network");
        esp_zb_factory_reset();   /* clears zb_storage, reboots the stack */
    }

    /* Button requested a join scan – safe to act here (inside Zigbee task) */
    if (s_do_join) {
        s_do_join = false;
        s_joined  = false;  /* reset so STEERING signal updates LED correctly */
        ESP_LOGI(TAG, "Button: forcing Zigbee network scan (leave + rejoin)");
        esp_zb_bdb_start_top_level_commissioning(
            ESP_ZB_BDB_MODE_NETWORK_STEERING);
    }

    inject_frame_t *f;
    while (xQueueReceive(s_inject_queue, &f, 0) == pdTRUE) {
        if (!f) continue;

        esp_zb_zcl_custom_cluster_cmd_req_t cmd = {
            .zcl_basic_cmd = {
                .dst_addr_u.addr_short = f->dst_addr,
                .dst_endpoint          = f->dst_ep,
                .src_endpoint          = MY_ENDPOINT,
            },
            .address_mode  = ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT,
            .profile_id    = f->profile_id,
            .cluster_id    = f->cluster_id,
            .direction     = f->direction,
            .custom_cmd_id = f->cmd_id,
            .data = {
                .type  = ESP_ZB_ZCL_ATTR_TYPE_OCTET_STRING,
                .size  = f->payload_len,
                .value = f->payload,
            },
        };
        uint8_t ret = esp_zb_zcl_custom_cluster_cmd_req(&cmd);
        if (ret != 0) {
            ESP_LOGW(TAG, "inject 0x%04x cluster 0x%04x failed (%u)",
                     f->dst_addr, f->cluster_id, ret);
        }
        free(f);
    }
    esp_zb_scheduler_alarm(drain_inject_queue, 0, 50);
}

/* ------------------------------------------------------------------ */
/*  ZCL action handler – forward frames to the UDP tunnel              */
/* ------------------------------------------------------------------ */
static esp_err_t zb_action_handler(esp_zb_core_action_callback_id_t cb_id,
                                    const void *message)
{
    if (!s_tunnel_cb) return ESP_OK;

    switch (cb_id) {

    case ESP_ZB_CORE_CMD_CUSTOM_CLUSTER_REQ_CB_ID: {
        const esp_zb_zcl_custom_cluster_command_message_t *cmd = message;
        s_tunnel_cb(cmd->info.src_address.u.short_addr,
                    cmd->info.src_endpoint,
                    MY_ENDPOINT, MY_ENDPOINT,
                    cmd->info.cluster,
                    cmd->info.profile,
                    cmd->info.command.id,
                    cmd->info.command.direction,
                    (const uint8_t *)cmd->data.value,
                    (uint16_t)cmd->data.size);
        break;
    }

    case ESP_ZB_CORE_REPORT_ATTR_CB_ID: {
        const esp_zb_zcl_report_attr_message_t *rep = message;

        /* Serialise: [2B attr_id][1B type][NB value] */
        uint8_t buf[MAX_PAYLOAD];
        buf[0] = (uint8_t)(rep->attribute.id & 0xFF);
        buf[1] = (uint8_t)(rep->attribute.id >> 8);
        buf[2] = (uint8_t)rep->attribute.data.type;

        uint16_t val_len = rep->attribute.data.size;
        if (val_len > (uint16_t)(MAX_PAYLOAD - 3))
            val_len = (uint16_t)(MAX_PAYLOAD - 3);
        if (rep->attribute.data.value && val_len > 0)
            memcpy(buf + 3, rep->attribute.data.value, val_len);
        uint16_t total = (uint16_t)(3 + val_len);

        s_tunnel_cb(rep->src_address.u.short_addr,
                    rep->src_endpoint,
                    0xFFFF, MY_ENDPOINT,
                    rep->cluster,
                    MY_PROFILE_ID,
                    0x0A,
                    ESP_ZB_ZCL_CMD_DIRECTION_TO_SRV,
                    buf, total);
        break;
    }

    default:
        break;
    }
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  Signal handler                                                      */
/* ------------------------------------------------------------------ */
void esp_zb_app_signal_handler(esp_zb_app_signal_t *signal_struct)
{
    uint32_t                *p   = signal_struct->p_app_signal;
    esp_err_t                err = signal_struct->esp_err_status;
    esp_zb_app_signal_type_t sig = (esp_zb_app_signal_type_t)(*p);

    switch (sig) {

    case ESP_ZB_ZDO_SIGNAL_SKIP_STARTUP:
        ESP_LOGI(TAG, "Zigbee stack ready – initialising BDB");
        esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_INITIALIZATION);
        break;

    case ESP_ZB_BDB_SIGNAL_DEVICE_FIRST_START:
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Ready – press button 5 s to join a Zigbee network");
            /* Start the drain loop now so it can pick up the join flag */
            esp_zb_scheduler_alarm(drain_inject_queue, 0, 200);
        } else {
            ESP_LOGE(TAG, "BDB init error: %s", esp_err_to_name(err));
        }
        break;

    case ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT:
        if (err == ESP_OK) {
            s_joined = true;
            ESP_LOGI(TAG, "Rejoined network  PAN=0x%04hx  ch=%d",
                     esp_zb_get_pan_id(), esp_zb_get_current_channel());
            led_status_set(LED_STATE_CONNECTED);
            esp_zb_scheduler_alarm(drain_inject_queue, 0, 200);
            /* Explicitly broadcast device announcement so Z2M can discover
             * and interview this device.  The stack should do this
             * automatically but doesn't reliably on rejoin. */
            esp_zb_zdo_device_announcement_req();
            ESP_LOGI(TAG, "Device announcement sent");
        } else {
            ESP_LOGW(TAG, "Rejoin failed – rescanning in 5 s");
            esp_zb_scheduler_alarm(retry_steering_cb, 0, 5000);
        }
        break;

    case ESP_ZB_BDB_SIGNAL_STEERING:
        if (err == ESP_OK) {
            s_joined = true;
            ESP_LOGI(TAG, "Joined network  PAN=0x%04hx  ch=%d",
                     esp_zb_get_pan_id(), esp_zb_get_current_channel());
            led_status_set(LED_STATE_CONNECTED);
            esp_zb_scheduler_alarm(drain_inject_queue, 0, 200);
            /* Same as above – ensure Z2M receives the announcement */
            esp_zb_zdo_device_announcement_req();
            ESP_LOGI(TAG, "Device announcement sent");
        } else {
            ESP_LOGW(TAG, "No network found – retrying in 5 s");
            esp_zb_scheduler_alarm(retry_steering_cb, 0, 5000);
        }
        break;

    case ESP_ZB_ZDO_SIGNAL_LEAVE:
        s_joined = false;
        ESP_LOGW(TAG, "Left the network – rescanning in 5 s");
        led_status_set(LED_STATE_CONNECTING);
        esp_zb_scheduler_alarm(retry_steering_cb, 0, 5000);
        break;

    default:
        ESP_LOGD(TAG, "Signal 0x%x  status=%s", sig, esp_err_to_name(err));
        break;
    }
}

/* ------------------------------------------------------------------ */
/*  Zigbee task                                                         */
/* ------------------------------------------------------------------ */
static void esp_zb_task(void *pv)
{
    esp_zb_cfg_t nwk_cfg = {
        .esp_zb_role         = ESP_ZB_DEVICE_TYPE_ROUTER,
        .install_code_policy = false,
        .nwk_cfg.zczr_cfg    = { .max_children = 10 },
    };
    esp_zb_init(&nwk_cfg);

    esp_zb_basic_cluster_cfg_t basic_cfg = {
        .zcl_version  = ESP_ZB_ZCL_BASIC_ZCL_VERSION_DEFAULT_VALUE,
        .power_source = ESP_ZB_ZCL_BASIC_POWER_SOURCE_MAINS_SINGLE_PHASE,
    };

    /* These two strings are the fingerprint Z2M uses to look up the device.
     * They must match the zigbeeModel / vendor fields in the external converter. */
    char manufacturer[] = "OldGuyDev";
    char model[]        = "zigbridge-01";

    esp_zb_attribute_list_t *basic_cluster = esp_zb_basic_cluster_create(&basic_cfg);
    esp_zb_basic_cluster_add_attr(basic_cluster,
        ESP_ZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, manufacturer);
    esp_zb_basic_cluster_add_attr(basic_cluster,
        ESP_ZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, model);

    esp_zb_identify_cluster_cfg_t identify_cfg = { .identify_time = 0 };

    esp_zb_cluster_list_t *clusters = esp_zb_zcl_cluster_list_create();
    esp_zb_cluster_list_add_basic_cluster(
        clusters,
        basic_cluster,
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);
    esp_zb_cluster_list_add_identify_cluster(
        clusters,
        esp_zb_identify_cluster_create(&identify_cfg),
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    esp_zb_endpoint_config_t ep_cfg = {
        .endpoint           = MY_ENDPOINT,
        .app_profile_id     = MY_PROFILE_ID,
        .app_device_id      = MY_DEVICE_ID,
        .app_device_version = 0,
    };
    esp_zb_ep_list_t *ep_list = esp_zb_ep_list_create();
    esp_zb_ep_list_add_ep(ep_list, clusters, ep_cfg);
    esp_zb_device_register(ep_list);

    esp_zb_core_action_handler_register(zb_action_handler);
    esp_zb_set_tx_power(20);

    /* Scan all channels – we don't know which channel the existing network is on */
    ESP_ERROR_CHECK(esp_zb_set_channel_mask(ESP_ZB_TRANSCEIVER_ALL_CHANNELS_MASK));

    ESP_ERROR_CHECK(esp_zb_start(false));
    esp_zb_stack_main_loop();
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void zigbee_init(void)
{
    s_inject_queue = xQueueCreate(MAX_INJECT_QUEUE, sizeof(inject_frame_t *));
    configASSERT(s_inject_queue);

    esp_zb_platform_config_t platform_cfg = {
        .radio_config = { .radio_mode = ZB_RADIO_MODE_NATIVE },
        .host_config  = { .host_connection_mode = ZB_HOST_CONNECTION_MODE_NONE },
    };
    ESP_ERROR_CHECK(esp_zb_platform_config(&platform_cfg));

    xTaskCreate(esp_zb_task, "esp_zb_task", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "Zigbee router task started – scanning for network");
}

void zigbee_factory_reset(void)
{
    s_do_factory = true;
    ESP_LOGW(TAG, "Zigbee factory reset requested");
}

void zigbee_join_network(void)
{
    /* Only set the flag here – the drain callback (Zigbee task context)
     * will pick it up and call esp_zb_bdb_start_top_level_commissioning.
     * Calling Zigbee scheduler APIs directly from another FreeRTOS task
     * is not thread-safe and silently does nothing. */
    s_do_join = true;
    ESP_LOGI(TAG, "Join requested – will execute in Zigbee task context");
}

void zigbee_set_tunnel_callback(zigbee_tunnel_cb_t cb)
{
    s_tunnel_cb = cb;
}

void zigbee_inject_frame(uint16_t src_addr, uint8_t  src_ep,
                         uint16_t dst_addr, uint8_t  dst_ep,
                         uint16_t cluster_id, uint16_t profile_id,
                         uint8_t  cmd_id,   uint8_t  direction,
                         const uint8_t *payload, uint16_t len)
{
    if (!s_inject_queue) return;

    inject_frame_t *f = malloc(sizeof(inject_frame_t));
    if (!f) { ESP_LOGE(TAG, "inject_frame malloc failed"); return; }

    f->src_addr    = src_addr;
    f->src_ep      = src_ep;
    f->dst_addr    = dst_addr;
    f->dst_ep      = dst_ep;
    f->cluster_id  = cluster_id;
    f->profile_id  = profile_id;
    f->cmd_id      = cmd_id;
    f->direction   = direction;
    f->payload_len = (len > MAX_PAYLOAD) ? MAX_PAYLOAD : len;
    memcpy(f->payload, payload, f->payload_len);

    if (xQueueSend(s_inject_queue, &f, pdMS_TO_TICKS(10)) != pdTRUE) {
        ESP_LOGW(TAG, "inject queue full – frame dropped");
        free(f);
    }
}