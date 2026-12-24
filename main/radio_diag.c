/**
 * radio_diag.c  –  802.15.4 reception statistics and trace (see radio_diag.h)
 *
 * Hooks (link option --wrap, see CMakeLists.txt):
 *   ezb_plat_radio_receive_done / transmit_started / transmit_done
 *       called by the native radio port and by zb_vlink.c, always with the
 *       Zigbee lock held.
 *   ieee802154_set_txrx_pti
 *       called by the 802.15.4 driver, also from its ISR.
 *
 * The hooks only copy a few bytes into a queue; formatting and logging is
 * done by a low-priority task.  A child waits only some 20 ms for the answer
 * to its poll, so logging in place would cause the fault we look for.
 */

#include "radio_diag.h"
#include "mac_frame.h"
#include "log_sink.h"
#include "zb_vlink.h"
#include "esp_zigbee.h"
#include "ezbee/platform/radio.h"
#include "esp_attr.h"
#include "esp_coex_i154.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdio.h>

static const char *TAG = "RADIO";

#define LINK_STATUS_PERIOD_S  15
#define MAX_NEIGHBOURS        64
#define TRACE_QUEUE_LEN       48

#define MAC_CMD_DATA_REQUEST  0x04

/* ------------------------------------------------------------------ */
/*  Priority against WiFi                                               */
/* ------------------------------------------------------------------ */
/* ieee802154_txrx_scene_t from the driver's private header */
enum { SCENE_TX = 1, SCENE_RX = 2 };

void __real_ieee802154_set_txrx_pti(int scene);
void __wrap_ieee802154_set_txrx_pti(int scene);

static DRAM_ATTR volatile radio_prio_t s_prio = RADIO_PRIO_DEFAULT;

void IRAM_ATTR __wrap_ieee802154_set_txrx_pti(int scene)
{
    radio_prio_t prio = s_prio;
    if (prio != RADIO_PRIO_DEFAULT && (scene == SCENE_TX || scene == SCENE_RX)) {
        esp_coex_ieee802154_txrx_pti_set((ieee802154_coex_event_t)prio);
    } else {
        __real_ieee802154_set_txrx_pti(scene);
    }
}

void radio_diag_set_prio(radio_prio_t prio)
{
    s_prio = prio;
}

/* ------------------------------------------------------------------ */
/*  Per-neighbour reception                                             */
/* ------------------------------------------------------------------ */
typedef struct {
    uint16_t addr;
    uint32_t frames;
    uint32_t link_status;
    int32_t  rssi_sum;
} neighbour_t;

static neighbour_t s_nb[MAX_NEIGHBOURS];
static int         s_nb_count;
static int64_t     s_since_us;

/* Link status: NWK command, radius 1, originated by the MAC sender itself */
static bool is_link_status(const uint8_t *p, uint8_t len, const mac_hdr_t *h)
{
    const uint8_t *n = p + h->hdr_len;
    if (FC_TYPE(h->fc) != FC_TYPE_DATA || len < h->hdr_len + 8) return false;
    uint16_t src = (uint16_t)(n[4] | (n[5] << 8));
    return (n[0] & 0x03) == 1 && n[2] == 0xFC && n[3] == 0xFF &&
           n[6] == 1 && src == h->src_short;
}

static void count_neighbour(const ezb_radio_frame_t *f, uint8_t len, const mac_hdr_t *h)
{
    uint16_t peer;
    if (h->src_mode != ADDR_SHORT) return;
    if (zb_vlink_get_peer(&peer) && peer == h->src_short) return;   /* tunnel */

    neighbour_t *nb = NULL;
    for (int i = 0; i < s_nb_count; i++) {
        if (s_nb[i].addr == h->src_short) { nb = &s_nb[i]; break; }
    }
    if (!nb) {
        if (s_nb_count == MAX_NEIGHBOURS) return;
        nb  = &s_nb[s_nb_count++];
        *nb = (neighbour_t){ .addr = h->src_short };
    }
    nb->frames++;
    nb->rssi_sum += f->info.rx.rssi;
    if (is_link_status(f->psdu, len, h)) nb->link_status++;
}

/* ------------------------------------------------------------------ */
/*  Trace                                                               */
/* ------------------------------------------------------------------ */
typedef struct {
    int64_t   t_us;
    int32_t   took_us;         /* TX: from start to completion               */
    int32_t   after_poll_us;   /* TX: since this address polled, or -1       */
    ezb_err_t err;
    bool      tx;
    bool      pending;         /* RX: our ACK announced waiting data         */
    int8_t    rssi;
    uint8_t   payload[8];      /* MAC command ID or NWK header               */
    uint8_t   payload_len;
    mac_hdr_t h;
} trace_t;

static QueueHandle_t s_trace_q;
static uint32_t      s_trace_lost;
static int64_t       s_tx_start_us;
static mac_hdr_t     s_poll_hdr;
static int64_t       s_poll_us;

static bool is_poll(const trace_t *t)
{
    return FC_TYPE(t->h.fc) == FC_TYPE_CMD && t->payload_len &&
           t->payload[0] == MAC_CMD_DATA_REQUEST;
}

/* Only unicasts and MAC commands: they are what a join consists of. */
static bool worth_tracing(const mac_hdr_t *h)
{
    if (FC_TYPE(h->fc) == FC_TYPE_CMD) return true;
    return FC_TYPE(h->fc) == FC_TYPE_DATA &&
           !(h->dst_mode == ADDR_SHORT && h->dst_short == 0xFFFF);
}

static void copy_payload(trace_t *t, const uint8_t *psdu, uint8_t len)
{
    uint8_t n = (uint8_t)(len - t->h.hdr_len);
    t->payload_len = n > sizeof(t->payload) ? sizeof(t->payload) : n;
    memcpy(t->payload, psdu + t->h.hdr_len, t->payload_len);
}

static void push(const trace_t *t)
{
    if (!s_trace_q || xQueueSend(s_trace_q, t, 0) != pdTRUE) s_trace_lost++;
}

static const char *cmd_name(uint8_t cmd)
{
    switch (cmd) {
    case 0x01: return "association request";
    case 0x02: return "association response";
    case 0x03: return "disassociation";
    case 0x04: return "poll";
    case 0x06: return "orphan notification";
    case 0x07: return "beacon request";
    case 0x08: return "realignment";
    default:   return "MAC command";
    }
}

static void format_addr(char *out, size_t size, uint8_t mode, uint16_t s, const uint8_t *e)
{
    uint16_t peer;
    if (mode == ADDR_SHORT) {
        bool tunnel = zb_vlink_is_link_up() && zb_vlink_get_peer(&peer) && peer == s;
        snprintf(out, size, "0x%04x%s", s, tunnel ? " (peer)" : "");
    } else if (mode == ADDR_EXT) {
        snprintf(out, size, "%02x%02x%02x%02x%02x%02x%02x%02x",
                 e[7], e[6], e[5], e[4], e[3], e[2], e[1], e[0]);
    } else {
        snprintf(out, size, "-");
    }
}

static void format_content(char *out, size_t size, const trace_t *t)
{
    const uint8_t *n = t->payload;
    if (FC_TYPE(t->h.fc) == FC_TYPE_CMD) {
        snprintf(out, size, "%s", t->payload_len ? cmd_name(n[0]) : "MAC command");
    } else if (t->payload_len < 8) {
        snprintf(out, size, "short data");
    } else {
        /* Without NWK security: on a join this is the network key. */
        snprintf(out, size, "%s 0x%02x%02x->0x%02x%02x%s",
                 (n[0] & 0x03) == 1 ? "NWK command" : "data",
                 n[5], n[4], n[3], n[2], (n[1] & 0x02) ? "" : " UNSECURED");
    }
}

static void trace_task(void *pv)
{
    trace_t  t;
    char     addr[24], what[48], extra[48];
    uint32_t lost_reported = 0;

    while (1) {
        if (xQueueReceive(s_trace_q, &t, portMAX_DELAY) != pdTRUE) continue;
        unsigned s  = (unsigned)(t.t_us / 1000000);
        unsigned ms = (unsigned)(t.t_us / 1000 % 1000);
        format_content(what, sizeof(what), &t);

        if (t.tx) {
            format_addr(addr, sizeof(addr), t.h.dst_mode, t.h.dst_short, t.h.dst_ext);
            extra[0] = '\0';
            if (t.after_poll_us >= 0) {
                snprintf(extra, sizeof(extra), ", started %" PRId32 " ms after its poll",
                         t.after_poll_us / 1000);
            }
            ESP_LOGD(TAG, "%u.%03u > %s %s: %s, took %" PRId32 " ms%s", s, ms, addr, what,
                     t.err == EZB_ERR_NONE ? "ok" :
                     t.err == EZB_ERR_MAC_NO_ACK ? "NO ACK" : "FAILED",
                     t.took_us / 1000, extra);
        } else {
            format_addr(addr, sizeof(addr), t.h.src_mode, t.h.src_short, t.h.src_ext);
            ESP_LOGD(TAG, "%u.%03u < %s %s, %d dBm%s", s, ms, addr, what, t.rssi,
                     is_poll(&t) ? (t.pending ? ", data waiting" : ", nothing waiting") : "");
        }
        if (s_trace_lost != lost_reported) {
            lost_reported = s_trace_lost;
            ESP_LOGD(TAG, "%" PRIu32 " trace entries lost so far", lost_reported);
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Hooks into the radio platform API                                   */
/* ------------------------------------------------------------------ */
void __real_ezb_plat_radio_receive_done(ezb_radio_frame_t *frame, ezb_err_t error);
void __wrap_ezb_plat_radio_receive_done(ezb_radio_frame_t *frame, ezb_err_t error);
void __real_ezb_plat_radio_transmit_started(ezb_radio_frame_t *frame);
void __wrap_ezb_plat_radio_transmit_started(ezb_radio_frame_t *frame);
void __real_ezb_plat_radio_transmit_done(ezb_radio_frame_t *frame, ezb_radio_frame_t *ack,
                                         ezb_err_t error);
void __wrap_ezb_plat_radio_transmit_done(ezb_radio_frame_t *frame, ezb_radio_frame_t *ack,
                                         ezb_err_t error);

void __wrap_ezb_plat_radio_receive_done(ezb_radio_frame_t *frame, ezb_err_t error)
{
    if (error == EZB_ERR_NONE && frame && frame->psdu && frame->length > FCS_LEN) {
        uint8_t len = (uint8_t)(frame->length - FCS_LEN);
        trace_t t   = { .t_us = esp_timer_get_time() };
        if (mac_parse(frame->psdu, len, &t.h)) {
            count_neighbour(frame, len, &t.h);
            if (log_sink_debug_enabled() && worth_tracing(&t.h)) {
                t.rssi    = frame->info.rx.rssi;
                t.pending = frame->info.rx.acked_with_pending;
                copy_payload(&t, frame->psdu, len);
                if (is_poll(&t)) {
                    s_poll_hdr = t.h;
                    s_poll_us  = t.t_us;
                }
                push(&t);
            }
        }
    }
    __real_ezb_plat_radio_receive_done(frame, error);
}

void __wrap_ezb_plat_radio_transmit_started(ezb_radio_frame_t *frame)
{
    s_tx_start_us = esp_timer_get_time();
    __real_ezb_plat_radio_transmit_started(frame);
}

void __wrap_ezb_plat_radio_transmit_done(ezb_radio_frame_t *frame, ezb_radio_frame_t *ack,
                                         ezb_err_t error)
{
    if (log_sink_debug_enabled() && frame && frame->psdu && frame->length > FCS_LEN) {
        uint8_t len = (uint8_t)(frame->length - FCS_LEN);
        trace_t t   = { .t_us = esp_timer_get_time(), .tx = true, .err = error,
                        .after_poll_us = -1 };
        if (mac_parse(frame->psdu, len, &t.h) && worth_tracing(&t.h)) {
            t.took_us = (int32_t)(t.t_us - s_tx_start_us);
            bool polled = s_poll_us && t.h.dst_mode == s_poll_hdr.src_mode &&
                (t.h.dst_mode == ADDR_SHORT
                     ? t.h.dst_short == s_poll_hdr.src_short
                     : memcmp(t.h.dst_ext, s_poll_hdr.src_ext, 8) == 0);
            if (polled && s_tx_start_us - s_poll_us < 10 * 1000000LL) {
                t.after_poll_us = (int32_t)(s_tx_start_us - s_poll_us);
            }
            copy_payload(&t, frame->psdu, len);
            push(&t);
        }
    }
    __real_ezb_plat_radio_transmit_done(frame, ack, error);
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void radio_diag_init(void)
{
    if (s_trace_q) return;
    s_since_us = esp_timer_get_time();
    s_trace_q  = xQueueCreate(TRACE_QUEUE_LEN, sizeof(trace_t));
    configASSERT(s_trace_q);
    xTaskCreate(trace_task, "radio_trace", 3584, NULL, 1, NULL);
}

void radio_diag_reset(void)
{
    esp_zigbee_lock_acquire(portMAX_DELAY);
    s_nb_count = 0;
    s_since_us = esp_timer_get_time();
    esp_zigbee_lock_release();
}

void radio_diag_report(char *buf, size_t size)
{
    static const char *const prio_name[] = { "default", "high", "middle", "low" };
    static neighbour_t nb[MAX_NEIGHBOURS];      /* only the HTTP task calls this */

    esp_zigbee_lock_acquire(portMAX_DELAY);
    int      count  = s_nb_count;
    unsigned window = (unsigned)((esp_timer_get_time() - s_since_us) / 1000000);
    memcpy(nb, s_nb, sizeof(nb));
    esp_zigbee_lock_release();

    wifi_ps_type_t ps = WIFI_PS_NONE;
    esp_wifi_get_ps(&ps);

    int n = snprintf(buf, size, "ps=%s prio=%s window=%u expected=%u\n",
                     ps == WIFI_PS_NONE ? "none" : ps == WIFI_PS_MIN_MODEM ? "min" : "max",
                     prio_name[s_prio], window, window / LINK_STATUS_PERIOD_S);
    for (int i = 0; i < count && n > 0 && (size_t)n < size; i++) {
        n += snprintf(buf + n, size - n, "0x%04x link_status=%" PRIu32 " frames=%" PRIu32
                      " rssi=%d\n", nb[i].addr, nb[i].link_status, nb[i].frames,
                      (int)(nb[i].rssi_sum / (int32_t)nb[i].frames));
    }

    /* Tasks in which the Zigbee stack runs: least stack ever left, in bytes */
    static const char *const task_name[] = { "zigbee", "udp_rx", "vlink_tx" };
    for (int i = 0; i < 3 && n > 0 && (size_t)n < size; i++) {
        TaskHandle_t task = xTaskGetHandle(task_name[i]);
        if (!task) continue;
        n += snprintf(buf + n, size - n, "stack_free %s=%u\n", task_name[i],
                      (unsigned)uxTaskGetStackHighWaterMark(task));
    }
    if (n > 0 && (size_t)n < size) {
        snprintf(buf + n, size - n, "heap_free min=%u\n",
                 (unsigned)esp_get_minimum_free_heap_size());
    }
}
