// Copyright (c) 2026 OldGuyDevelopment

/**
 * bridge_status.c  –  what the bridge reports about itself over Zigbee
 */

#include "bridge_status.h"
#include "led_status.h"
#include "udp_comm.h"
#include "wifi.h"
#include "zb_vlink.h"
#include "zigbee_driver.h"
#include "esp_zigbee.h"
#include "ezbee/zha.h"
#include "ezbee/zcl/cluster/analog_input_desc.h"
#include "ezbee/zcl/cluster/binary_input_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdio.h>

static const char *TAG = "STATUS";

/* Zigbee2MQTT and ZHA create an entity for every Binary Input and Analog Input
 * cluster on their own and name it after the description.  An endpoint holds
 * one of each, so the values are spread over several endpoints.
 * z2m_converter/ogbridge.mjs relies on the same numbers. */
enum {
    VAL_TUNNEL = 0,         /* the peer is heard                       */
    VAL_PROBLEM,            /* down, or frames were lost just now      */
    VAL_MISSED,             /* device messages not passed on           */
    VAL_WIFI_DBM,
    VAL_LOST,               /* tunnel frames given up                  */
    VAL_DELAY_MS,           /* mean time until the peer confirmed      */
    VAL_UPTIME_H,
    VAL_IP,                 /* last number, tells the boxes apart      */
    VAL_COUNT
};
#define VAL_BIT(v)          (1u << (v))
#define VALS_ALL            (VAL_BIT(VAL_COUNT) - 1)
#define VALS_STATE          (VAL_BIT(VAL_TUNNEL) | VAL_BIT(VAL_PROBLEM))

#define LAST_EP             6

/* BACnet engineering units.  There is none for dBm: Zigbee2MQTT shows 200 as
 * dBm, but ZHA as dBmV, so the unit is part of the name. */
#define UNIT_HOURS          71
#define UNIT_NONE           95
#define UNIT_MS             159

typedef struct {
    uint8_t     ep;
    uint16_t    unit;           /* 0: Binary Input, else Analog Input */
    float       resolution;
    const char *name;           /* ZCL string: length first */
} point_t;

static const point_t s_points[VAL_COUNT] = {
    [VAL_TUNNEL]   = { 1, 0,          0,    "\x06" "Tunnel"          },
    [VAL_PROBLEM]  = { 2, 0,          0,    "\x0e" "Tunnel problem"  },
    [VAL_MISSED]   = { 4, UNIT_NONE,  1,    "\x0f" "Missed messages" },
    [VAL_WIFI_DBM] = { 1, UNIT_NONE,  1,    "\x0f" "WiFi signal dBm" },
    [VAL_LOST]     = { 3, UNIT_NONE,  1,    "\x0c" "Lost packets"    },
    [VAL_DELAY_MS] = { 2, UNIT_MS,    1,    "\x0c" "Tunnel delay"    },
    [VAL_UPTIME_H] = { 5, UNIT_HOURS, 0.1f, "\x06" "Uptime"          },
    [VAL_IP]       = { 6, UNIT_NONE,  1,    "\x14" "IP address ends with" },
};

/* Present Value is attribute 0x0055 in both clusters */
#define ATTR_PRESENT_VALUE  EZB_ZCL_ATTR_ANALOG_INPUT_PRESENT_VALUE_ID
_Static_assert((int)ATTR_PRESENT_VALUE == (int)EZB_ZCL_ATTR_BINARY_INPUT_PRESENT_VALUE_ID,
               "attribute ids differ");

#define COORDINATOR_EP      1
#define TICK_MS             1000
#define REPORT_PERIOD_US    (5LL * 60 * 1000 * 1000)
#define RETRY_US            (15LL * 1000 * 1000)
#define INTERVIEW_US        (60LL * 1000 * 1000)    /* nobody listens before it ends */
#define START_GRACE_US      (45LL * 1000 * 1000)

typedef union {
    bool  b;
    float f;
} value_t;

static value_t           s_values[VAL_COUNT];   /* written by the status task only */
static volatile uint32_t s_ip;              /* whole address, 0: no WiFi        */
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
/*  Clusters                                                            */
/* ------------------------------------------------------------------ */
static uint16_t cluster_id(const point_t *p)
{
    return p->unit ? EZB_ZCL_CLUSTER_ID_ANALOG_INPUT : EZB_ZCL_CLUSTER_ID_BINARY_INPUT;
}

static ezb_zcl_cluster_desc_t create_cluster(const point_t *p)
{
    ezb_zcl_cluster_desc_t c;
    if (!p->unit) {
        c = ezb_zcl_binary_input_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_SERVER);
        ESP_ERROR_CHECK(ezb_zcl_binary_input_cluster_desc_add_attr(c,
            EZB_ZCL_ATTR_BINARY_INPUT_DESCRIPTION_ID, p->name));
        return c;
    }
    c = ezb_zcl_analog_input_create_cluster_desc(NULL, EZB_ZCL_CLUSTER_SERVER);
    ESP_ERROR_CHECK(ezb_zcl_analog_input_cluster_desc_add_attr(c,
        EZB_ZCL_ATTR_ANALOG_INPUT_DESCRIPTION_ID, p->name));
    ESP_ERROR_CHECK(ezb_zcl_analog_input_cluster_desc_add_attr(c,
        EZB_ZCL_ATTR_ANALOG_INPUT_ENGINEERING_UNITS_ID, &p->unit));
    ESP_ERROR_CHECK(ezb_zcl_analog_input_cluster_desc_add_attr(c,
        EZB_ZCL_ATTR_ANALOG_INPUT_RESOLUTION_ID, &p->resolution));
    return c;
}

void bridge_status_add_clusters(ezb_af_device_desc_t dev, ezb_af_ep_desc_t ep1)
{
    for (uint8_t ep_id = 1; ep_id <= LAST_EP; ep_id++) {
        ezb_af_ep_desc_t ep = ep1;
        if (ep_id > 1) {
            ezb_af_ep_config_t cfg = {
                .ep_id          = ep_id,
                .app_profile_id = EZB_AF_HA_PROFILE_ID,
                .app_device_id  = EZB_ZHA_SIMPLE_SENSOR_DEVICE_ID,
            };
            ep = ezb_af_create_endpoint_desc(&cfg);
        }
        for (int v = 0; v < VAL_COUNT; v++) {
            if (s_points[v].ep != ep_id) continue;
            ESP_ERROR_CHECK(ezb_af_endpoint_add_cluster_desc(ep, create_cluster(&s_points[v])));
        }
        if (ep_id > 1) ESP_ERROR_CHECK(ezb_af_device_add_endpoint_desc(dev, ep));
    }
}

/* ------------------------------------------------------------------ */
/*  Reports                                                             */
/* ------------------------------------------------------------------ */
static void report_done(ezb_af_user_cnf_t *cnf, void *ctx)
{
    uint32_t v = (uint32_t)(uintptr_t)ctx;
    if (cnf->status == 0) return;
    ESP_LOGD(TAG, "Report of \"%s\" failed (0x%02x)", s_points[v].name + 1, cnf->status);
    if (VAL_BIT(v) & VALS_STATE) s_state_failed = true;
}

static ezb_err_t report_attr(uint8_t ep, uint16_t cluster, uint16_t attr, const void *value, void *ctx)
{
    ezb_zcl_status_t st = ezb_zcl_set_attr_value(ep, cluster, EZB_ZCL_CLUSTER_SERVER, attr,
                                                 EZB_ZCL_STD_MANUF_CODE, value, false);
    if (st != EZB_ZCL_STATUS_SUCCESS) {
        ESP_LOGW(TAG, "Value 0x%04x/0x%04x not taken over (0x%02x)", cluster, attr, (unsigned)st);
    }
    ezb_zcl_report_attr_cmd_t cmd = {
        .cmd_ctrl = {
            .dst_addr   = { .addr_mode = EZB_ADDR_MODE_SHORT, .u.short_addr = 0x0000 },
            .dst_ep     = COORDINATOR_EP,
            .src_ep     = ep,
            .cluster_id = cluster,
            .manuf_code = EZB_ZCL_STD_MANUF_CODE,
            .fc         = { .direction = EZB_ZCL_CMD_DIRECTION_TO_CLI, .dis_default_rsp = 1 },
            .cnf_ctx    = { .cb = report_done, .user_ctx = ctx },
        },
        .payload.attr_id = attr,
    };
    return ezb_zcl_report_attr_cmd_req(&cmd);
}

/* Entities that appear by themselves can only show numbers.  So the whole
 * address goes out as text as well, for the ZHA description and the converter
 * for Zigbee2MQTT, in the attribute for the location (up to 16 characters). */
static void report_ip_text(void *ctx)
{
    uint32_t ip = s_ip;
    char     text[17];                      /* ZCL string: length first */
    int      n = ip ? snprintf(text + 1, sizeof(text) - 1, "%u.%u.%u.%u", (unsigned)(ip & 0xff),
                               (unsigned)(ip >> 8 & 0xff), (unsigned)(ip >> 16 & 0xff), (unsigned)(ip >> 24))
                    : snprintf(text + 1, sizeof(text) - 1, "no WiFi");
    text[0] = (char)n;
    ezb_err_t err = report_attr(1, EZB_ZCL_CLUSTER_ID_BASIC, EZB_ZCL_ATTR_BASIC_LOCATION_DESCRIPTION_ID,
                                text, ctx);
    if (err != EZB_ERR_NONE) ESP_LOGW(TAG, "Report of the IP address not sent (%d)", (int)err);
}

/* Runs in the Zigbee task */
static void send_report(void *ctx)
{
    uint32_t       v = (uint32_t)(uintptr_t)ctx;
    const point_t *p = &s_points[v];
    if (v == VAL_IP) report_ip_text(ctx);   /* first: ZHA reads it when the number arrives */
    ezb_err_t err = report_attr(p->ep, cluster_id(p), ATTR_PRESENT_VALUE, &s_values[v], ctx);
    if (err != EZB_ERR_NONE) {
        ESP_LOGW(TAG, "Report of \"%s\" not sent (%d)", p->name + 1, (int)err);
        if (VAL_BIT(v) & VALS_STATE) s_state_failed = true;
    }
}

static void update_values(void)
{
    udp_comm_stats_t u;
    udp_comm_get_stats(&u);
    bool tunnel = zb_vlink_is_link_up();
    s_values[VAL_TUNNEL].b   = tunnel;
    s_values[VAL_PROBLEM].b  = !tunnel || u.trouble;
    s_values[VAL_MISSED].f   = s_missed;
    s_values[VAL_WIFI_DBM].f = wifi_get_rssi();
    s_values[VAL_LOST].f     = u.lost;
    s_values[VAL_DELAY_MS].f = u.mean_ms;
    s_values[VAL_UPTIME_H].f = (uint32_t)(esp_timer_get_time() / 360000000) / 10.0f;
    s_ip                     = wifi_get_ip();
    s_values[VAL_IP].f       = s_ip >> 24;
}

static void status_task(void *pv)
{
    uint32_t pending = 0;
    int64_t  all_due = 0, retry_due = 0;
    bool     tunnel = false, problem = false;
    uint32_t ip = 0;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        expire_tracks();
        update_values();

        int64_t         now = esp_timer_get_time();
        zigbee_status_t zb;
        bool            joined = zigbee_get_status(&zb) && zb.joined;
        led_status_identify(joined && zb.identifying);
        /* After a restart the tunnel needs a few seconds: no false alarm */
        if (!s_values[VAL_TUNNEL].b && now < START_GRACE_US) continue;
        if (!joined) {
            all_due = now + INTERVIEW_US;
            continue;
        }

        if (s_values[VAL_TUNNEL].b != tunnel || s_values[VAL_PROBLEM].b != problem) {
            tunnel  = s_values[VAL_TUNNEL].b;
            problem = s_values[VAL_PROBLEM].b;
            pending |= VALS_STATE;
            ESP_LOGI(TAG, "Tunnel %s%s", tunnel ? "active" : "inactive",
                     tunnel && problem ? ", but frames get lost" : "");
        }
        if (s_ip != ip) {
            ip       = s_ip;
            pending |= VAL_BIT(VAL_IP);
        }
        if (now >= all_due) {
            all_due  = now + REPORT_PERIOD_US;
            pending |= VALS_ALL;
        }
        if (s_state_failed && now >= retry_due) {
            s_state_failed = false;
            retry_due      = now + RETRY_US;
            pending       |= VALS_STATE;
        }
        if (pending) {                      /* one per second, state first */
            uint32_t v = (uint32_t)__builtin_ctz(pending);
            pending &= ~VAL_BIT(v);
            if (esp_zigbee_task_queue_post(send_report, (void *)(uintptr_t)v) != ESP_OK) {
                pending |= VAL_BIT(v);
            }
        }
    }
}

void bridge_status_start(void)
{
    xTaskCreate(status_task, "status", 4096, NULL, 2, NULL);
}
