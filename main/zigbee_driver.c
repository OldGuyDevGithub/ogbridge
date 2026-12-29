// Copyright (c) 2026 OldGuyDevelopment

/**
 * zigbee_driver.c  –  Zigbee router (esp-zigbee-lib 2.x)
 *
 * This device joins an EXISTING Zigbee network as a router.  It never forms
 * its own network.  Extending the network across WiFi is done by zb_vlink,
 * which makes the peer OG Bridge a regular radio neighbour of this stack –
 * this file only runs a plain router.
 *
 * Join flow:
 *   SKIP_STARTUP -> INITIALIZATION -> FIRST_START  (factory new: wait for button)
 *                                  -> REBOOT       (resume stored network)
 *   button       -> STEERING (scan + join), retried every 10 s on failure
 *
 * Router rejoin on reboot is disabled on purpose: the remote OG Bridge
 * usually has no Zigbee neighbour in radio range, so a beacon-based rejoin
 * would fail.  It resumes the stored network and reaches the rest of the
 * mesh through the virtual link instead.
 *
 * Threading: every stack call made outside the Zigbee task is wrapped in
 * esp_zigbee_lock_acquire()/release().
 */

#include "zigbee_driver.h"
#include "bridge_status.h"
#include "esp_zigbee.h"
#include "ezbee/zha.h"
#include "led_status.h"
#include "radio_board.h"
#include "nvs_flash.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "ZIGBEE";

#define MY_ENDPOINT        1
#define ALL_CHANNELS_MASK  0x07FFF800u        /* channels 11..26 */
#define RETRY_MS           10000u
#define PERMIT_JOIN_S      180

/* The C6 radio cannot serve WiFi and Zigbee at once: about half of the Zigbee
 * frames got lost, and devices could not join.  See radio/README.md. */
#if !CONFIG_ZB_RADIO_SPINEL_UART
#error "The external radio (second chip) is required: delete sdkconfig and build again"
#endif

/* UART to the external radio */
#define RCP_RX_GPIO        10            /* <- TX of the radio, its GPIO 5 */
#define RCP_TX_GPIO        11            /* -> RX of the radio, its GPIO 4 */

/* ZCL character strings: first byte = length.  Must match the Z2M converter. */
#define MANUFACTURER_NAME  "\x09" "OldGuyDev"
#define MODEL_IDENTIFIER   "\x0b" "ogbridge-01"

static volatile bool      s_device_ready = false;   /* endpoints registered */
static volatile bool      s_started = false;   /* lock exists, API usable */
static esp_timer_handle_t s_retry_timer;

/* ------------------------------------------------------------------ */
/*  Retry timer (runs in the esp_timer task → takes the Zigbee lock)   */
/* ------------------------------------------------------------------ */
static void retry_timer_cb(void *arg)
{
    (void)arg;
    esp_zigbee_lock_acquire(portMAX_DELAY);
    if (!ezb_bdb_dev_joined()) {
        led_status_set(LED_STATE_ZB_SCANNING);
        ESP_LOGI(TAG, "Retrying network join scan...");
        ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_STEERING);
    }
    esp_zigbee_lock_release();
}

static void schedule_retry(void)
{
    esp_timer_stop(s_retry_timer);          /* at most one pending retry */
    esp_timer_start_once(s_retry_timer, (uint64_t)RETRY_MS * 1000u);
}

/* ------------------------------------------------------------------ */
/*  Signal handler (Zigbee task, lock held)                             */
/* ------------------------------------------------------------------ */
static void log_network(const char *what)
{
    ESP_LOGI(TAG, "%s  PAN=0x%04hx  ch=%u  short=0x%04hx", what,
             ezb_nwk_get_panid(), ezb_nwk_get_current_channel(),
             ezb_nwk_get_short_address());
}

static void annce_done_cb(const ezb_zdo_device_annce_req_result_t *result, void *ctx)
{
    (void)result;
    (void)ctx;
}

static void send_device_announce(void)
{
    ezb_zdo_device_annce_req_t req = { .cb = annce_done_cb, .user_ctx = NULL };
    if (ezb_zdo_device_annce_req(&req) == EZB_ERR_NONE) {
        ESP_LOGI(TAG, "Device announcement sent");
    }
}

/* ------------------------------------------------------------------ */
/*  Diagnostics: after a failed join, log which networks are audible    */
/*  and whether they accept new devices.                                */
/* ------------------------------------------------------------------ */
#define SCAN_MAX_NETS  8

static ezb_nwk_active_scan_result_t s_nets[SCAN_MAX_NETS];   /* best beacon per PAN */
static uint8_t                      s_net_count;

static void scan_cb(ezb_nwk_active_scan_result_t *r, void *ctx)
{
    (void)ctx;
    if (r) {
        uint8_t i = 0;
        while (i < s_net_count && s_nets[i].panid != r->panid) i++;
        if (i == SCAN_MAX_NETS) return;
        if (i == s_net_count) {
            s_nets[s_net_count++] = *r;
        } else {
            bool open = s_nets[i].permit_join || r->permit_join;
            bool room = s_nets[i].router_capacity || r->router_capacity;
            if (r->rssi > s_nets[i].rssi) s_nets[i] = *r;
            s_nets[i].permit_join     = open;
            s_nets[i].router_capacity = room;
        }
        return;
    }
    if (s_net_count == 0) ESP_LOGW(TAG, "No Zigbee network in range");
    for (uint8_t i = 0; i < s_net_count; i++) {
        ESP_LOGI(TAG, "  heard PAN 0x%04x ch %u, best %d dBm, joining %s%s",
                 s_nets[i].panid, s_nets[i].channel_number, s_nets[i].rssi,
                 s_nets[i].permit_join ? "OPEN" : "closed",
                 s_nets[i].router_capacity ? "" : ", no room for routers");
    }
}

static void log_audible_networks(void)
{
    ezb_nwk_scan_req_t req = {
        .scan_type      = EZB_NWK_SCAN_TYPE_ACTIVE,
        .scan_duration  = 3,
        .scan_channels  = ALL_CHANNELS_MASK,
        .active_scan_cb = scan_cb,
    };
    s_net_count = 0;
    ezb_err_t err = ezb_nwk_scan(&req);
    if (err != EZB_ERR_NONE) ESP_LOGW(TAG, "Diagnostic scan failed (%d)", (int)err);
}

/* "0x00158d..." as Zigbee2MQTT shows it; the stack stores it LSB first. */
#define IEEE_FMT      "0x%02x%02x%02x%02x%02x%02x%02x%02x"
#define IEEE_ARG(a)   (a).u8[7], (a).u8[6], (a).u8[5], (a).u8[4], \
                      (a).u8[3], (a).u8[2], (a).u8[1], (a).u8[0]

static bool zb_signal_handler(const ezb_app_signal_t *app_signal)
{
    ezb_app_signal_type_t sig = ezb_app_signal_get_type(app_signal);

    switch (sig) {
    case EZB_ZDO_SIGNAL_SKIP_STARTUP:
        ESP_LOGI(TAG, "Zigbee stack ready – initialising BDB");
        ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_INITIALIZATION);
        break;

    case EZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case EZB_BDB_SIGNAL_DEVICE_REBOOT: {
        ezb_bdb_comm_status_t st =
            *(const ezb_bdb_comm_status_t *)ezb_app_signal_get_params(app_signal);
        if (st != EZB_BDB_STATUS_SUCCESS) {
            ESP_LOGW(TAG, "%s failed (0x%02x) – retrying",
                     ezb_app_signal_to_string(sig), st);
            led_status_set(LED_STATE_ZB_DISCONNECTED);
            schedule_retry();
        } else if (ezb_bdb_is_factory_new()) {
            led_status_set(LED_STATE_ZB_DISCONNECTED);
            ESP_LOGI(TAG, "Factory new – hold the button 5 s to join a network");
        } else {
            log_network("Resumed network");
            led_status_set(LED_STATE_CONNECTED);
            send_device_announce();
        }
        break;
    }

    case EZB_BDB_SIGNAL_STEERING: {
        ezb_bdb_comm_status_t st =
            *(const ezb_bdb_comm_status_t *)ezb_app_signal_get_params(app_signal);
        if (st == EZB_BDB_STATUS_SUCCESS) {
            log_network("Joined network");
            led_status_set(LED_STATE_CONNECTED);
        } else {
            ESP_LOGW(TAG, "Steering failed (0x%02x) – retrying in %u s",
                     st, (unsigned)(RETRY_MS / 1000));
            led_status_set(LED_STATE_ZB_DISCONNECTED);
            if (st == EZB_BDB_STATUS_NO_NETWORK) log_audible_networks();
            schedule_retry();
        }
        break;
    }

    case EZB_ZDO_SIGNAL_LEAVE:
        ESP_LOGW(TAG, "Left the network – rescanning in %u s",
                 (unsigned)(RETRY_MS / 1000));
        led_status_set(LED_STATE_ZB_DISCONNECTED);
        schedule_retry();
        break;

    /* Signals about other devices: which one, and what went wrong. */
    case EZB_ZDO_SIGNAL_DEVICE_ANNCE: {
        const ezb_zdo_signal_device_annce_params_t *p = ezb_app_signal_get_params(app_signal);
        ESP_LOGI(TAG, "Device " IEEE_FMT " announced as 0x%04x (%s)",
                 IEEE_ARG(p->device_addr), p->short_addr,
                 (p->capability & 0x08) ? "always listening" : "sleepy");
        break;
    }

    case EZB_ZDO_SIGNAL_LEAVE_INDICATION: {
        const ezb_zdo_signal_leave_indication_params_t *p = ezb_app_signal_get_params(app_signal);
        ESP_LOGI(TAG, "Device " IEEE_FMT " (0x%04x) leaves, type %d",
                 IEEE_ARG(p->device_addr), p->short_addr, (int)p->leave_type);
        break;
    }

    case EZB_ZDO_SIGNAL_DEVICE_UNAVAILABLE: {
        const ezb_zdo_signal_device_unavailable_params_t *p = ezb_app_signal_get_params(app_signal);
        ESP_LOGD(TAG, "Device " IEEE_FMT " (0x%04x) does not answer",
                 IEEE_ARG(p->device_addr), p->short_addr);
        break;
    }

    case EZB_NWK_SIGNAL_PERMIT_JOIN_STATUS: {
        const ezb_nwk_signal_permit_join_status_params_t *p = ezb_app_signal_get_params(app_signal);
        ESP_LOGI(TAG, "Joining %s (%u s)", p->duration ? "open" : "closed", p->duration);
        break;
    }

    case EZB_NWK_SIGNAL_NETWORK_STATUS: {
        const ezb_nwk_signal_network_status_params_t *p = ezb_app_signal_get_params(app_signal);
        ESP_LOGD(TAG, "Network status 0x%02x for 0x%04x%s", p->status, p->network_addr,
                 p->status == EZB_NWK_NETWORK_STATUS_INDIRECT_TRANSACTION_EXPIRY
                     ? " (sleepy child did not fetch its message)" : "");
        break;
    }

    default:
        ESP_LOGD(TAG, "Signal %s (0x%02x)", ezb_app_signal_to_string(sig), sig);
        break;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/*  Device model: one HA endpoint, Range Extender, Basic + Identify,   */
/*  own cluster with the state of the bridge                            */
/* ------------------------------------------------------------------ */
static void create_device(void)
{
    ezb_af_device_desc_t dev = ezb_af_create_device_desc();

    ezb_af_ep_config_t ep_cfg = {
        .ep_id              = MY_ENDPOINT,
        .app_profile_id     = EZB_AF_HA_PROFILE_ID,
        .app_device_id      = EZB_ZHA_RANGE_EXTENDER_DEVICE_ID,
        .app_device_version = 0,
    };
    ezb_af_ep_desc_t ep = ezb_af_create_endpoint_desc(&ep_cfg);

    ezb_zcl_basic_cluster_config_t basic_cfg = {
        .zcl_version  = EZB_ZCL_BASIC_ZCL_VERSION_DEFAULT_VALUE,
        .power_source = EZB_ZCL_BASIC_POWER_SOURCE_SINGLE_PHASE_MAINS,
    };
    ezb_zcl_cluster_desc_t basic =
        ezb_zcl_basic_create_cluster_desc(&basic_cfg, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_basic_cluster_desc_add_attr(basic,
        EZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, MANUFACTURER_NAME);
    ezb_zcl_basic_cluster_desc_add_attr(basic,
        EZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, MODEL_IDENTIFIER);
    /* The IP address as text, see bridge_status.c.  Not with the function for
     * Basic attributes: that one makes it writable and does not allow reports. */
    ESP_ERROR_CHECK(ezb_zcl_cluster_desc_add_manuf_attr(basic,
        EZB_ZCL_ATTR_BASIC_LOCATION_DESCRIPTION_ID, EZB_ZCL_ATTR_TYPE_STRING,
        EZB_ZCL_ATTR_ACCESS_READ | EZB_ZCL_ATTR_ACCESS_REPORTING,
        EZB_ZCL_STD_MANUF_CODE, "\x07" "no WiFi"));

    ezb_zcl_identify_cluster_config_t identify_cfg = { .identify_time = 0 };
    ezb_zcl_cluster_desc_t identify =
        ezb_zcl_identify_create_cluster_desc(&identify_cfg, EZB_ZCL_CLUSTER_SERVER);

    ESP_ERROR_CHECK(ezb_af_endpoint_add_cluster_desc(ep, basic));
    ESP_ERROR_CHECK(ezb_af_endpoint_add_cluster_desc(ep, identify));
    ESP_ERROR_CHECK(ezb_af_device_add_endpoint_desc(dev, ep));
    bridge_status_add_clusters(dev, ep);
    ESP_ERROR_CHECK(ezb_af_device_desc_register(dev));
}

/* ------------------------------------------------------------------ */
/*  Zigbee task                                                         */
/* ------------------------------------------------------------------ */
static void zigbee_task(void *pv)
{
    esp_zigbee_config_t cfg = {
        .device_config = {
            .device_type         = EZB_NWK_DEVICE_TYPE_ROUTER,
            .install_code_policy = false,
            .zczr_config         = { .max_children = 10 },
        },
        .platform_config = {
            .storage_partition_name = ZIGBEE_STORAGE_PARTITION,
            /* ESP32-H2 or second C6 with Espressif's ot_rcp firmware: it does the
             * 802.15.4 radio alone, the C6 radio belongs to WiFi. */
            .radio_config = {
                .radio_mode = ESP_ZIGBEE_RADIO_MODE_UART_RCP,
                .radio_uart_config = {
                    .port   = UART_NUM_1,
                    .rx_pin = RCP_RX_GPIO,
                    .tx_pin = RCP_TX_GPIO,
                    .uart_config = {
                        .baud_rate  = 460800,       /* fixed in ot_rcp */
                        .data_bits  = UART_DATA_8_BITS,
                        .parity     = UART_PARITY_DISABLE,
                        .stop_bits  = UART_STOP_BITS_1,
                        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
                        .source_clk = UART_SCLK_DEFAULT,
                    },
                },
            },
        },
    };
    radio_board_prepare(&cfg.platform_config.radio_config.radio_uart_config);
    ESP_ERROR_CHECK(esp_zigbee_init(&cfg));
    s_started = true;

    ESP_ERROR_CHECK(ezb_app_signal_add_handler(zb_signal_handler));
    /* We don't know the existing network's channel: scan all of them. */
    ESP_ERROR_CHECK(ezb_bdb_set_primary_channel_set(ALL_CHANNELS_MASK));
    ESP_ERROR_CHECK(ezb_bdb_set_secondary_channel_set(ALL_CHANNELS_MASK));
    ezb_bdb_set_router_rejoin_required(false);
    /* Accept weak parents.  With the stack's default minimum link quality,
     * steering ends with NO_NETWORK (0x03) although open networks are heard
     * (coordinator at -77 dBm has an LQI of only 3). */
    ESP_LOGI(TAG, "Minimum join LQI: %u -> 0", ezb_nwk_get_min_join_lqi());
    ezb_nwk_set_min_join_lqi(0);
    create_device();
    s_device_ready = true;
    ezb_set_tx_power(20);

    ESP_ERROR_CHECK(esp_zigbee_start(false));
    esp_zigbee_launch_mainloop();       /* does not return while running */

    s_started = s_device_ready = false;
    esp_zigbee_deinit();
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void zigbee_init(void)
{
    esp_err_t err = nvs_flash_init_partition(ZIGBEE_STORAGE_PARTITION);
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Zigbee storage corrupt or outdated – erasing");
        ESP_ERROR_CHECK(nvs_flash_erase_partition(ZIGBEE_STORAGE_PARTITION));
        err = nvs_flash_init_partition(ZIGBEE_STORAGE_PARTITION);
    }
    ESP_ERROR_CHECK(err);

    const esp_timer_create_args_t targs = {
        .callback = retry_timer_cb,
        .name     = "zb_retry",
    };
    ESP_ERROR_CHECK(esp_timer_create(&targs, &s_retry_timer));

    /* A request to the external radio takes 4.5 KB; 6144 left only 844 bytes. */
    xTaskCreate(zigbee_task, "zigbee", 10240, NULL, 5, NULL);
    ESP_LOGI(TAG, "Zigbee router task started");
}

bool zigbee_is_running(void)
{
    return s_started;
}

bool zigbee_lock(void)
{
    return s_started && esp_zigbee_lock_acquire(portMAX_DELAY);
}

void zigbee_join_network(void)
{
    if (!s_started) {
        ESP_LOGW(TAG, "Join ignored – stack not running yet");
        return;
    }
    esp_zigbee_lock_acquire(portMAX_DELAY);
    if (ezb_bdb_dev_joined()) {
        ESP_LOGI(TAG, "Opening network for joining (%d s)", PERMIT_JOIN_S);
        ezb_bdb_open_network(PERMIT_JOIN_S);
    } else {
        led_status_set(LED_STATE_ZB_SCANNING);
        ESP_LOGI(TAG, "Starting network steering (join)");
        ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_STEERING);
    }
    esp_zigbee_lock_release();
}

void zigbee_factory_reset(void)
{
    ESP_LOGW(TAG, "Zigbee factory reset");
    if (s_started) {
        esp_zigbee_lock_acquire(portMAX_DELAY);
        esp_zigbee_factory_reset();          /* clears datasets, restarts */
    }
    nvs_flash_erase_partition(ZIGBEE_STORAGE_PARTITION);
}

/* ------------------------------------------------------------------ */
/*  Ping: a node descriptor request, every Zigbee device answers it     */
/* ------------------------------------------------------------------ */
#define PING_WAIT_MS  15000

static SemaphoreHandle_t s_ping_done;
static uint32_t          s_ping_id;
static bool              s_ping_ok;

static void ping_cb(const ezb_zdo_node_desc_req_result_t *result, void *user_ctx)
{
    if ((uint32_t)(uintptr_t)user_ctx != s_ping_id) return;     /* a late answer */
    s_ping_ok = result->error == EZB_ERR_NONE && result->rsp;
    xSemaphoreGive(s_ping_done);
}

int zigbee_ping_coordinator(void)
{
    if (!s_started) return -1;
    if (!s_ping_done) s_ping_done = xSemaphoreCreateBinary();
    if (!s_ping_done) return -1;

    esp_zigbee_lock_acquire(portMAX_DELAY);
    xSemaphoreTake(s_ping_done, 0);
    s_ping_id++;
    ezb_zdo_node_desc_req_t req = {
        .dst_nwk_addr = 0x0000,
        .field        = { .nwk_addr_of_interest = 0x0000 },
        .cb           = ping_cb,
        .user_ctx     = (void *)(uintptr_t)s_ping_id,
    };
    int64_t t0     = esp_timer_get_time();
    bool    queued = ezb_bdb_dev_joined() && ezb_zdo_node_desc_req(&req) == EZB_ERR_NONE;
    esp_zigbee_lock_release();

    if (!queued || xSemaphoreTake(s_ping_done, pdMS_TO_TICKS(PING_WAIT_MS)) != pdTRUE || !s_ping_ok) {
        return -1;
    }
    return (int)((esp_timer_get_time() - t0) / 1000);
}

bool zigbee_get_status(zigbee_status_t *st)
{
    if (!st || !s_started) return false;
    if (!esp_zigbee_lock_acquire(pdMS_TO_TICKS(100))) return false;

    ezb_extaddr_t ext;
    st->joined     = ezb_bdb_dev_joined();
    st->identifying = s_device_ready && ezb_zcl_is_identifying(MY_ENDPOINT);
    st->short_addr = ezb_nwk_get_short_address();
    st->pan_id     = ezb_nwk_get_panid();
    st->channel    = ezb_nwk_get_current_channel();
    ezb_nwk_get_extended_address(&ext);
    memcpy(st->ext_addr, ext.u8, sizeof(st->ext_addr));

    esp_zigbee_lock_release();
    return true;
}
