// Copyright (c) 2026 OldGuyDevelopment

/**
 * bridge_status.c  –  what the bridge reports about itself over Zigbee
 */

#include "bridge_status.h"
#include "udp_comm.h"
#include "wifi.h"
#include "zb_vlink.h"
#include "zigbee_driver.h"
#include "esp_zigbee.h"
#include "ezbee/zha.h"
#include "ezbee/zcl/cluster/custom.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <inttypes.h>

static const char *TAG = "STATUS";

/* Must match z2m_converter/zigbridge.mjs */
#define CLUSTER_ID          0xFC5A
enum {
    ATTR_TUNNEL = 0,        /* bool: the peer is heard                       */
    ATTR_PROBLEM,           /* bool: down, or frames were lost just now      */
    ATTR_MISSED,            /* u32:  device messages not passed on           */
    ATTR_WIFI_DBM,          /* s8                                            */
    ATTR_LOST,              /* u32:  tunnel frames given up                  */
    ATTR_DELAY_MS,          /* u16:  mean time until the peer confirmed      */
    ATTR_UPTIME_MIN,        /* u32                                           */
    ATTR_COUNT
};
#define ATTR_BIT(a)         (1u << (a))
#define ATTRS_ALL           (ATTR_BIT(ATTR_COUNT) - 1)
#define ATTRS_STATE         (ATTR_BIT(ATTR_TUNNEL) | ATTR_BIT(ATTR_PROBLEM))

#define COORDINATOR_EP      1
#define TICK_MS             1000
#define REPORT_PERIOD_US    (5LL * 60 * 1000 * 1000)
#define RETRY_US            (15LL * 1000 * 1000)
#define START_GRACE_US      (45LL * 1000 * 1000)

typedef struct {
    bool     tunnel;
    bool     problem;
    int8_t   wifi_dbm;
    uint16_t delay_ms;
    uint32_t missed;
    uint32_t lost;
    uint32_t uptime_min;
} values_t;

static uint8_t           s_ep;
static values_t          s_values;          /* written by the status task only  */
static volatile bool     s_state_failed;    /* a state report got no answer     */

/* ------------------------------------------------------------------ */
/*  Device messages: taken over from the device, passed on or not?      */
/* ------------------------------------------------------------------ */
/* The stack repeats a frame on its own, over the tunnel or the air, and may
 * also drop it without sending it once (no route).  So the way in is counted,
 * not the failures on the way out: what nobody confirmed in time is missed. */
#define TRACK_LEN           64
#define TRACK_US            (15LL * 1000 * 1000)    /* tunnel gives up after 10 s */

typedef struct {
    int64_t  t_us;                          /* 0 = free */
    uint16_t src;
    uint8_t  seq;
    bool     delivered;
} track_t;

static track_t           s_track[TRACK_LEN];
static uint32_t          s_missed;
static portMUX_TYPE      s_track_mux = portMUX_INITIALIZER_UNLOCKED;

/* NWK header: frame control (2), destination (2), source (2), radius, sequence */
static bool nwk_to_coordinator(const mac_hdr_t *h, const uint8_t *psdu, uint8_t len,
                               uint16_t *src, uint8_t *seq)
{
    if (FC_TYPE(h->fc) != FC_TYPE_DATA || h->hdr_len + 8 > len) return false;
    const uint8_t *n = psdu + h->hdr_len;
    if ((n[0] & 0x03) != 0 || n[2] != 0 || n[3] != 0) return false;
    *src = (uint16_t)(n[4] | (n[5] << 8));
    *seq = n[7];
    return true;
}

static track_t *find_track(uint16_t src, uint8_t seq)
{
    for (int i = 0; i < TRACK_LEN; i++) {
        if (s_track[i].t_us && s_track[i].src == src && s_track[i].seq == seq) return &s_track[i];
    }
    return NULL;
}

void bridge_status_frame_in(const mac_hdr_t *h, const uint8_t *psdu, uint8_t len)
{
    uint16_t src;
    uint8_t  seq;
    /* Only what the device itself handed to us, not what others relay */
    if (h->dst_mode != ADDR_SHORT || h->dst_short == 0xFFFF || h->src_mode != ADDR_SHORT ||
        !nwk_to_coordinator(h, psdu, len, &src, &seq) || src != h->src_short) return;

    uint16_t peer;
    if (zb_vlink_get_peer(&peer) && peer == src) return;

    portENTER_CRITICAL(&s_track_mux);
    if (!find_track(src, seq)) {
        for (int i = 0; i < TRACK_LEN; i++) {
            if (s_track[i].t_us) continue;
            s_track[i] = (track_t){ .t_us = esp_timer_get_time(), .src = src, .seq = seq };
            break;
        }
    }
    portEXIT_CRITICAL(&s_track_mux);
}

void bridge_status_frame_delivered(const mac_hdr_t *h, const uint8_t *psdu, uint8_t len)
{
    uint16_t src;
    uint8_t  seq;
    if (!nwk_to_coordinator(h, psdu, len, &src, &seq)) return;
    portENTER_CRITICAL(&s_track_mux);
    track_t *t = find_track(src, seq);
    if (t) t->delivered = true;             /* kept: the device may repeat it */
    portEXIT_CRITICAL(&s_track_mux);
}

static void expire_tracks(void)
{
    int64_t  now = esp_timer_get_time();
    uint16_t src = 0;
    int      missed = 0;
    portENTER_CRITICAL(&s_track_mux);
    for (int i = 0; i < TRACK_LEN; i++) {
        if (!s_track[i].t_us || now - s_track[i].t_us < TRACK_US) continue;
        if (!s_track[i].delivered) {
            missed++;
            src = s_track[i].src;
        }
        s_track[i].t_us = 0;
    }
    s_missed += missed;
    portEXIT_CRITICAL(&s_track_mux);
    if (missed) ESP_LOGW(TAG, "%d device message(s) not passed on, last from 0x%04x", missed, src);
}

uint32_t bridge_status_missed(void)
{
    return s_missed;
}

/* ------------------------------------------------------------------ */
/*  Cluster                                                             */
/* ------------------------------------------------------------------ */
static const struct {
    uint8_t type;
    void   *value;
} s_attrs[ATTR_COUNT] = {
    [ATTR_TUNNEL]     = { EZB_ZCL_ATTR_TYPE_BOOL,   &s_values.tunnel     },
    [ATTR_PROBLEM]    = { EZB_ZCL_ATTR_TYPE_BOOL,   &s_values.problem    },
    [ATTR_MISSED]     = { EZB_ZCL_ATTR_TYPE_UINT32, &s_values.missed     },
    [ATTR_WIFI_DBM]   = { EZB_ZCL_ATTR_TYPE_INT8,   &s_values.wifi_dbm   },
    [ATTR_LOST]       = { EZB_ZCL_ATTR_TYPE_UINT32, &s_values.lost       },
    [ATTR_DELAY_MS]   = { EZB_ZCL_ATTR_TYPE_UINT16, &s_values.delay_ms   },
    [ATTR_UPTIME_MIN] = { EZB_ZCL_ATTR_TYPE_UINT32, &s_values.uptime_min },
};

void bridge_status_add_cluster(ezb_af_ep_desc_t ep, uint8_t ep_id)
{
    s_ep = ep_id;
    ezb_zcl_custom_cluster_config_t cfg = { .cluster_id = CLUSTER_ID };
    ezb_zcl_cluster_desc_t cluster =
        ezb_zcl_custom_create_cluster_desc(&cfg, EZB_ZCL_CLUSTER_SERVER);
    for (uint16_t a = 0; a < ATTR_COUNT; a++) {
        ESP_ERROR_CHECK(ezb_zcl_custom_cluster_desc_add_attr(cluster, a, s_attrs[a].type,
            EZB_ZCL_ATTR_ACCESS_READ | EZB_ZCL_ATTR_ACCESS_REPORTING, s_attrs[a].value));
    }
    ESP_ERROR_CHECK(ezb_af_endpoint_add_cluster_desc(ep, cluster));
}

/* ------------------------------------------------------------------ */
/*  Reports                                                             */
/* ------------------------------------------------------------------ */
static void report_done(ezb_af_user_cnf_t *cnf, void *ctx)
{
    uint32_t attr = (uint32_t)(uintptr_t)ctx;
    if (cnf->status == 0) return;
    ESP_LOGD(TAG, "Report of attribute %" PRIu32 " failed (0x%02x)", attr, cnf->status);
    if (ATTR_BIT(attr) & ATTRS_STATE) s_state_failed = true;
}

/* Runs in the Zigbee task */
static void send_report(void *ctx)
{
    uint16_t a = (uint16_t)(uintptr_t)ctx;
    ezb_zcl_set_attr_value(s_ep, CLUSTER_ID, EZB_ZCL_CLUSTER_SERVER, a,
                           EZB_ZCL_STD_MANUF_CODE, s_attrs[a].value, false);
    ezb_zcl_report_attr_cmd_t cmd = {
        .cmd_ctrl = {
            .dst_addr   = { .addr_mode = EZB_ADDR_MODE_SHORT, .u.short_addr = 0x0000 },
            .dst_ep     = COORDINATOR_EP,
            .src_ep     = s_ep,
            .cluster_id = CLUSTER_ID,
            .manuf_code = EZB_ZCL_STD_MANUF_CODE,
            .fc         = { .direction = EZB_ZCL_CMD_DIRECTION_TO_CLI, .dis_default_rsp = 1 },
            .cnf_ctx    = { .cb = report_done, .user_ctx = ctx },
        },
        .payload.attr_id = a,
    };
    ezb_err_t err = ezb_zcl_report_attr_cmd_req(&cmd);
    if (err != EZB_ERR_NONE) {
        ESP_LOGW(TAG, "Report of attribute %u not sent (%d)", a, (int)err);
        if (ATTR_BIT(a) & ATTRS_STATE) s_state_failed = true;
    }
}

static void update_values(void)
{
    udp_comm_stats_t u;
    udp_comm_get_stats(&u);
    s_values.tunnel     = zb_vlink_is_link_up();
    s_values.problem    = !s_values.tunnel || u.trouble;
    s_values.missed     = s_missed;
    s_values.wifi_dbm   = wifi_get_rssi();
    s_values.lost       = u.lost;
    s_values.delay_ms   = u.mean_ms > UINT16_MAX ? UINT16_MAX : (uint16_t)u.mean_ms;
    s_values.uptime_min = (uint32_t)(esp_timer_get_time() / 60000000);
}

static void status_task(void *pv)
{
    uint32_t pending = 0;
    int64_t  all_due = 0, retry_due = 0;
    bool     tunnel = false, problem = false;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        expire_tracks();
        update_values();

        int64_t         now = esp_timer_get_time();
        zigbee_status_t zb;
        /* After a restart the tunnel needs a few seconds: no false alarm */
        if (!s_values.tunnel && now < START_GRACE_US) continue;
        if (!zigbee_get_status(&zb) || !zb.joined) continue;

        if (s_values.tunnel != tunnel || s_values.problem != problem) {
            tunnel  = s_values.tunnel;
            problem = s_values.problem;
            pending |= ATTRS_STATE;
            ESP_LOGI(TAG, "Tunnel %s%s", tunnel ? "active" : "inactive",
                     tunnel && problem ? ", but frames get lost" : "");
        }
        if (now >= all_due) {
            all_due  = now + REPORT_PERIOD_US;
            pending |= ATTRS_ALL;
        }
        if (s_state_failed && now >= retry_due) {
            s_state_failed = false;
            retry_due      = now + RETRY_US;
            pending       |= ATTRS_STATE;
        }
        if (pending) {                      /* one per second, state first */
            uint32_t a = (uint32_t)__builtin_ctz(pending);
            pending &= ~ATTR_BIT(a);
            if (esp_zigbee_task_queue_post(send_report, (void *)(uintptr_t)a) != ESP_OK) {
                pending |= ATTR_BIT(a);
            }
        }
    }
}

void bridge_status_start(void)
{
    xTaskCreate(status_task, "status", 4096, NULL, 2, NULL);
}
