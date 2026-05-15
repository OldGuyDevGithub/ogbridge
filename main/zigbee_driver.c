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
#undef  LOG_LOCAL_LEVEL
#define LOG_LOCAL_LEVEL ESP_LOG_DEBUG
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

/* Raw NWK frame tunnel */
#define MAX_NWK_LEN      124   /* max NWK frame: 127 PSDU - 9 MAC hdr - 2 FCS */
#define MAX_RAW_QUEUE    8
/* Zigbee broadcast address mask (kept for future retransmit path) */
#define NWK_IS_BCAST(a)  ((a) >= 0xFFF8u)

/* ------------------------------------------------------------------ */
/*  ZCL inject queue (UDP → Zigbee, drained in Zigbee scheduler)      */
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

/* ------------------------------------------------------------------ */
/*  Raw NWK inject queue (UDP → radio, drained in Zigbee scheduler)   */
/* ------------------------------------------------------------------ */
typedef struct {
    uint16_t nwk_dst;
    uint16_t nwk_len;
    uint8_t  nwk_data[MAX_NWK_LEN];
} raw_inject_t;

/* Duplicate-suppression table: skip forwarding (nwk_src, nwk_seq) we've seen. */
#define DEDUP_ENTRIES 32
typedef struct { uint16_t src; uint8_t seq; } dedup_entry_t;
static dedup_entry_t s_dedup[DEDUP_ENTRIES];
static uint8_t       s_dedup_head = 0;

static QueueHandle_t           s_inject_queue     = NULL;
static QueueHandle_t           s_raw_inject_queue = NULL;
static zigbee_tunnel_cb_t      s_tunnel_cb        = NULL;
static zigbee_raw_tunnel_cb_t  s_raw_tunnel_cb    = NULL;
static bool                    s_joined           = false;
/* Prevents SIGNAL_LEAVE and SIGNAL_STEERING from both scheduling a retry,
 * which would call esp_zb_bdb_start_top_level_commissioning() twice and
 * trigger a ZBOSS assertion at zdo_app.c:1125. */
static bool                    s_retry_pending    = false;

/* Set by any task, read+cleared inside the Zigbee scheduler only */
static volatile bool      s_do_join      = false;
static volatile bool      s_do_factory   = false;

/* ------------------------------------------------------------------ */
/*  Dedup helpers (called only from Zigbee task context)               */
/* ------------------------------------------------------------------ */
static bool dedup_seen(uint16_t nwk_src, uint8_t nwk_seq)
{
    for (int i = 0; i < DEDUP_ENTRIES; i++) {
        if (s_dedup[i].src == nwk_src && s_dedup[i].seq == nwk_seq)
            return true;
    }
    s_dedup[s_dedup_head].src = nwk_src;
    s_dedup[s_dedup_head].seq = nwk_seq;
    s_dedup_head = (uint8_t)((s_dedup_head + 1) % DEDUP_ENTRIES);
    return false;
}

/* ------------------------------------------------------------------ */
/*  Retry scheduling guard                                             */
/* ------------------------------------------------------------------ */
static void retry_steering_cb(uint8_t param);   /* forward declaration */

static void schedule_retry(uint32_t delay_ms)
{
    if (!s_retry_pending) {
        s_retry_pending = true;
        esp_zb_scheduler_alarm(retry_steering_cb, 0, delay_ms);
    } else {
        ESP_LOGD(TAG, "retry already pending – extra schedule ignored");
    }
}

/* ------------------------------------------------------------------ */
/*  Raw 802.15.4 frame capture + NWK tunnel forward                   */
/*                                                                     */
/*  Fires for EVERY received MAC data frame before ZBOSS sees it.     */
/*  Parses MAC header → NWK header, logs src/dst, and forwards to the */
/*  peer ESP via the UDP tunnel (deduped, excl. frames from/for us).  */
/*  Returns false so ZBOSS continues normal routing/processing.       */
/* ------------------------------------------------------------------ */
static bool raw_mac_rx_cb(const uint8_t *frame,
                          const esp_ieee802154_frame_info_t *info)
{
    (void)info;
    if (!frame) return false;

    /* frame[0] = PSDU length including 2-byte FCS */
    uint8_t plen = frame[0];
    if (plen < 11) return false;          /* too short for data + NWK hdr */
    const uint8_t *f = &frame[1];         /* PSDU start */

    /* ── 802.15.4 MAC Frame Control ─────────────────────────── */
    uint16_t mac_fc = (uint16_t)(f[0] | ((uint16_t)f[1] << 8));

    /* Only data frames (frame type bits [2:0] == 001) */
    if ((mac_fc & 0x0007u) != 0x0001u) return false;

    uint8_t off = 3;                       /* skip FC(2) + SEQ(1) */

    /* Destination address field */
    switch ((mac_fc >> 10) & 0x03u) {
    case 0x02: off += 4;  break;           /* PAN(2) + short(2) */
    case 0x03: off += 10; break;           /* PAN(2) + IEEE(8)  */
    default:               break;
    }

    /* Source address field */
    bool pan_compress = (mac_fc >> 6) & 0x01u;
    switch ((mac_fc >> 14) & 0x03u) {
    case 0x02:
        if (!pan_compress) off += 2;       /* optional src PAN */
        off += 2;  break;                  /* short(2) */
    case 0x03:
        if (!pan_compress) off += 2;
        off += 8;  break;                  /* IEEE(8) */
    default: break;
    }

    /* ── Zigbee NWK header (always 8 bytes, always plaintext) ── */
    /* Layout: FC(2) | dst(2) | src(2) | radius(1) | seq(1)      */
    if ((uint8_t)(off + 8u) > (uint8_t)(plen - 2u)) return false;

    const uint8_t *nwk = f + off;
    uint16_t nwk_fc  = (uint16_t)(nwk[0] | ((uint16_t)nwk[1] << 8));
    uint16_t nwk_dst = (uint16_t)(nwk[2] | ((uint16_t)nwk[3] << 8));
    uint16_t nwk_src = (uint16_t)(nwk[4] | ((uint16_t)nwk[5] << 8));
    uint8_t  radius  = nwk[6];
    uint8_t  nwk_seq = nwk[7];

    /* NWK frame type: 0=data, 1=cmd */
    const char *type_str = (nwk_fc & 0x03u) == 0x00u ? "data" : "cmd";

    ESP_LOGD(TAG, "NWK %s  0x%04x → 0x%04x  radius=%u seq=%u  %uB",
             type_str, nwk_src, nwk_dst, radius, nwk_seq, plen);

    /* ── Forward to peer via UDP tunnel ────────────────────────────── */
    /* Skip if: not joined, no callback, TTL expired, frame is from us,
     * frame is addressed only to us, or we already forwarded this seq. */
    if (s_joined && s_raw_tunnel_cb && radius > 0) {
        uint16_t my_addr = esp_zb_get_short_address();
        if (nwk_src != my_addr && nwk_dst != my_addr) {
            if (!dedup_seen(nwk_src, nwk_seq)) {
                /* NWK payload: from NWK FC byte to end of PSDU (excl FCS) */
                uint16_t nwk_len = (uint16_t)(plen - 2u - off);
                if (nwk_len <= MAX_NWK_LEN) {
                    s_raw_tunnel_cb(f + off, nwk_len, nwk_dst, nwk_src, nwk_seq);
                }
            }
        }
    }

    return false;  /* let Zigbee stack route/process normally */
}

/* ------------------------------------------------------------------ */
static void retry_steering_cb(uint8_t param)
{
    (void)param;
    s_retry_pending = false;
    led_status_set(LED_STATE_ZB_SCANNING);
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
        s_do_join       = false;
        s_joined        = false;
        s_retry_pending = false;   /* cancel any queued retry; we're starting fresh */
        led_status_set(LED_STATE_ZB_SCANNING);
        ESP_LOGI(TAG, "Button: forcing Zigbee network scan (leave + rejoin)");
        esp_zb_bdb_start_top_level_commissioning(
            ESP_ZB_BDB_MODE_NETWORK_STEERING);
    }

    inject_frame_t *f;
    while (xQueueReceive(s_inject_queue, &f, 0) == pdTRUE) {
        if (!f) continue;

        ESP_LOGD(TAG, "UDP→ZB  dst=0x%04x ep=%u cluster=0x%04x cmd=0x%02x %u B",
                 f->dst_addr, f->dst_ep, f->cluster_id, f->cmd_id, f->payload_len);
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

    /* ── Raw NWK frame inject: retransmit on local radio ───────────── */
    /* Process one frame per drain cycle – previous TX finishes in <5 ms,
     * well within the 50 ms cycle, so the static pool buffer is safe. */
    raw_inject_t *rf;
    if (xQueueReceive(s_raw_inject_queue, &rf, 0) == pdTRUE && rf) {
        if (!s_joined) {
            free(rf);
        } else {
            uint16_t pan_id   = esp_zb_get_pan_id();
            uint16_t src_addr = esp_zb_get_short_address();
            bool is_bcast     = NWK_IS_BCAST(rf->nwk_dst);
            uint16_t mac_dst  = is_bcast ? 0xFFFFu : rf->nwk_dst;
            /* MAC FC: data|sec=0|FP=0|AR=!(bcast)|PIC=1|DST=short|VER=0|SRC=short */
            uint8_t  fc_lo    = is_bcast ? 0x41u : 0x61u;
            /* Total PSDU = 9 (MAC hdr) + nwk_len + 2 (FCS) */
            uint16_t psdu_len = (uint16_t)(9u + rf->nwk_len + 2u);

            /* Raw NWK retransmission via esp_ieee802154_transmit() is intentionally
             * disabled: calling it from within ZBOSS's scheduler bypasses the ZBOSS
             * MAC state machine and the async TX_DONE interrupt can corrupt ZBOSS's
             * internal radio state, breaking beacon scans.  Frames are received from
             * the peer and logged here until a safe ZBOSS-level injection API is found. */
            ESP_LOGD(TAG, "raw peer frame →0x%04x  %u B  (retransmit disabled)",
                     rf->nwk_dst, rf->nwk_len);
            (void)pan_id; (void)src_addr; (void)is_bcast;
            (void)mac_dst; (void)fc_lo; (void)psdu_len;
            free(rf);
        }
    }

    esp_zb_scheduler_alarm(drain_inject_queue, 0, 50);
}

/* ------------------------------------------------------------------ */
/*  ZCL action handler – forward frames to the UDP tunnel              */
/* ------------------------------------------------------------------ */
static esp_err_t zb_action_handler(esp_zb_core_action_callback_id_t cb_id,
                                    const void *message)
{
    ESP_LOGD(TAG, "ZB action cb=0x%x  tunnel=%s",
             (unsigned)cb_id, s_tunnel_cb ? "yes" : "no");

    if (!s_tunnel_cb) return ESP_OK;

    switch (cb_id) {

    case ESP_ZB_CORE_CMD_CUSTOM_CLUSTER_REQ_CB_ID: {
        const esp_zb_zcl_custom_cluster_command_message_t *cmd = message;
        ESP_LOGD(TAG, "ZB→UDP  cmd  src=0x%04x ep=%u cluster=0x%04x cmd=0x%02x %u B",
                 cmd->info.src_address.u.short_addr, cmd->info.src_endpoint,
                 cmd->info.cluster, cmd->info.command.id, (unsigned)cmd->data.size);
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

        ESP_LOGD(TAG, "ZB→UDP  attr src=0x%04x ep=%u cluster=0x%04x attr=0x%04x %u B",
                 rep->src_address.u.short_addr, rep->src_endpoint,
                 rep->cluster, rep->attribute.id, (unsigned)total);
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

    case ESP_ZB_CORE_SET_ATTR_VALUE_CB_ID: {
        /* Fired when a ZCL command (On, Off, Level Move, etc.) causes an
         * attribute value to change on one of our registered clusters.
         * Serialize the same way as an attribute report and forward. */
        const esp_zb_zcl_set_attr_value_message_t *msg = message;

        uint8_t buf[MAX_PAYLOAD];
        buf[0] = (uint8_t)(msg->attribute.id & 0xFF);
        buf[1] = (uint8_t)(msg->attribute.id >> 8);
        buf[2] = (uint8_t)msg->attribute.data.type;

        uint16_t val_len = msg->attribute.data.size;
        if (val_len > (uint16_t)(MAX_PAYLOAD - 3))
            val_len = (uint16_t)(MAX_PAYLOAD - 3);
        if (msg->attribute.data.value && val_len > 0)
            memcpy(buf + 3, msg->attribute.data.value, val_len);
        uint16_t total = (uint16_t)(3 + val_len);

        /* SET_ATTR_VALUE info only has dst_endpoint + cluster, no src addr */
        ESP_LOGD(TAG, "ZB→UDP  set  cluster=0x%04x attr=0x%04x %u B",
                 msg->info.cluster, msg->attribute.id, (unsigned)total);
        s_tunnel_cb(0x0000,                 /* src addr not in this callback */
                    msg->info.dst_endpoint,
                    MY_ENDPOINT, MY_ENDPOINT,
                    msg->info.cluster,
                    MY_PROFILE_ID,
                    0x0A,                   /* Report Attributes command code */
                    ESP_ZB_ZCL_CMD_DIRECTION_TO_SRV,
                    buf, total);
        break;
    }

    default:
        ESP_LOGD(TAG, "ZB unhandled action cb=0x%x – not forwarded", (unsigned)cb_id);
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
            led_status_set(LED_STATE_ZB_DISCONNECTED);
            ESP_LOGI(TAG, "Ready – press button 5 s to join a Zigbee network");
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
            schedule_retry(5000);
        }
        break;

    case ESP_ZB_BDB_SIGNAL_STEERING:
        if (err == ESP_OK) {
            s_joined = true;
            ESP_LOGI(TAG, "Joined network  PAN=0x%04hx  ch=%d",
                     esp_zb_get_pan_id(), esp_zb_get_current_channel());
            led_status_set(LED_STATE_CONNECTED);
            esp_zb_scheduler_alarm(drain_inject_queue, 0, 200);
            esp_zb_zdo_device_announcement_req();
            ESP_LOGI(TAG, "Device announcement sent");
        } else {
            led_status_set(LED_STATE_ZB_DISCONNECTED);
            ESP_LOGW(TAG, "No network found – retrying in 5 s");
            schedule_retry(5000);
        }
        break;

    case ESP_ZB_ZDO_SIGNAL_LEAVE:
        s_joined = false;
        led_status_set(LED_STATE_ZB_DISCONNECTED);
        ESP_LOGW(TAG, "Left the network – rescanning in 5 s");
        schedule_retry(5000);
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
    esp_zb_mac_raw_frame_handler_register(raw_mac_rx_cb);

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

    /* Register common HA clusters so the APS/ZCL stack accepts attribute
     * reports for these types and delivers them to the action handler.
     * Without this, the stack rejects frames for unregistered clusters and
     * ESP_ZB_CORE_REPORT_ATTR_CB_ID is never fired for those devices. */
    esp_zb_on_off_cluster_cfg_t on_off_cfg = { .on_off = false };
    esp_zb_cluster_list_add_on_off_cluster(
        clusters,
        esp_zb_on_off_cluster_create(&on_off_cfg),
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    esp_zb_temperature_meas_cluster_cfg_t temp_cfg = {
        .measured_value = 0x8000,   /* 0x8000 = invalid/unknown */
        .min_value      = -4000,    /* -40 °C  (ZCL units: 0.01 °C) */
        .max_value      =  8500,    /*  85 °C */
    };
    esp_zb_cluster_list_add_temperature_meas_cluster(
        clusters,
        esp_zb_temperature_meas_cluster_create(&temp_cfg),
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    esp_zb_humidity_meas_cluster_cfg_t hum_cfg = {
        .measured_value = 0xFFFF,   /* invalid */
        .min_value      = 0,
        .max_value      = 10000,    /* 100 % */
    };
    esp_zb_cluster_list_add_humidity_meas_cluster(
        clusters,
        esp_zb_humidity_meas_cluster_create(&hum_cfg),
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    esp_zb_occupancy_sensing_cluster_cfg_t occ_cfg = {
        .occupancy             = 0,
        .sensor_type           = ESP_ZB_ZCL_OCCUPANCY_SENSING_OCCUPANCY_SENSOR_TYPE_PIR,
        .sensor_type_bitmap    = 0x01,   /* bit 0 = PIR */
    };
    esp_zb_cluster_list_add_occupancy_sensing_cluster(
        clusters,
        esp_zb_occupancy_sensing_cluster_create(&occ_cfg),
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
    s_inject_queue     = xQueueCreate(MAX_INJECT_QUEUE, sizeof(inject_frame_t *));
    s_raw_inject_queue = xQueueCreate(MAX_RAW_QUEUE,    sizeof(raw_inject_t *));
    configASSERT(s_inject_queue);
    configASSERT(s_raw_inject_queue);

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

void zigbee_set_raw_tunnel_callback(zigbee_raw_tunnel_cb_t cb)
{
    s_raw_tunnel_cb = cb;
}

void zigbee_inject_raw_frame(const uint8_t *nwk_payload, uint16_t nwk_len,
                              uint16_t nwk_dst)
{
    if (!s_raw_inject_queue) return;
    if (nwk_len > MAX_NWK_LEN) {
        ESP_LOGW(TAG, "raw inject: NWK frame too long (%u B), truncating", nwk_len);
        nwk_len = MAX_NWK_LEN;
    }

    raw_inject_t *rf = malloc(sizeof(raw_inject_t));
    if (!rf) { ESP_LOGW(TAG, "raw inject malloc failed"); return; }

    rf->nwk_dst = nwk_dst;
    rf->nwk_len = nwk_len;
    memcpy(rf->nwk_data, nwk_payload, nwk_len);

    if (xQueueSend(s_raw_inject_queue, &rf, pdMS_TO_TICKS(10)) != pdTRUE) {
        ESP_LOGW(TAG, "raw inject queue full – frame dropped");
        free(rf);
    }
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