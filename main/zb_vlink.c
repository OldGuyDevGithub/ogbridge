/**
 * zb_vlink.c  –  Zigbee virtual link (see zb_vlink.h)
 *
 * Execution contexts (verified against libesp-zigbee-idf.native 2.1.1):
 *   - The Zigbee main loop holds the (recursive) Zigbee lock while it runs
 *     esp_zigbee_platform_process(), which is where the stack calls
 *     ezb_plat_radio_transmit() and where the native port delivers
 *     ezb_plat_radio_transmit_done() / ezb_plat_radio_receive_done().
 *   - So our wrapper runs in the Zigbee task with the lock held, and our
 *     deferred transmit_done / receive_done calls take the same lock from
 *     another task, then wake the main loop with ezb_tasklet_signal_pending().
 *   - The stack processes a received frame synchronously inside
 *     receive_done (the native port releases the driver buffer right after
 *     the call), so a stack-local frame buffer is sufficient.
 *
 * ezb_radio_frame_t.length is the PHR value, i.e. it INCLUDES the 2-byte FCS;
 * the tunnel carries PSDUs without FCS.
 */

#include "zb_vlink.h"
#include "esp_zigbee.h"
#include "ezbee/platform/radio.h"
#include "ezbee/tasklet.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "VLINK";

/* Provided by the linker via -Wl,--wrap=ezb_plat_radio_transmit */
ezb_err_t __real_ezb_plat_radio_transmit(ezb_radio_frame_t *frame);
ezb_err_t __wrap_ezb_plat_radio_transmit(ezb_radio_frame_t *frame);

#define FCS_LEN             2u
#define PSDU_MAX            (EZB_RADIO_FRAME_MAX_SIZE - FCS_LEN)   /* 125 */

/* IEEE 802.15.4 frame control field */
#define FC_TYPE(fc)         ((fc) & 0x0007u)
#define FC_TYPE_DATA        0x0001u
#define FC_ACK_REQ          (1u << 5)
#define FC_PANID_COMP       (1u << 6)
#define FC_DST_MODE(fc)     (((fc) >> 10) & 0x3u)
#define FC_VERSION(fc)      (((fc) >> 12) & 0x3u)
#define FC_SRC_MODE(fc)     (((fc) >> 14) & 0x3u)
#define ADDR_NONE           0u
#define ADDR_SHORT          2u
#define ADDR_EXT            3u

/* Link quality presented to the stack for tunnelled frames: a "perfect"
 * neighbour, so the stack assigns link cost 1 to the tunnel. */
#define VLINK_RSSI          (-40)
#define VLINK_LQI           255u

#define TXQ_LEN             8
#define TX_TASK_PRIO        5
#define TX_TASK_STACK       4096

/* ------------------------------------------------------------------ */
/*  MAC header parsing                                                  */
/* ------------------------------------------------------------------ */
typedef struct {
    uint16_t fc;
    uint8_t  seq;
    uint8_t  dst_mode;
    uint16_t dst_pan;
    uint16_t dst_short;
    uint8_t  dst_ext[8];
    uint8_t  src_mode;
    uint16_t src_short;
    uint8_t  src_ext[8];
} mac_hdr_t;

/* Parses an IEEE 802.15.4-2003/2006 MAC header.  2015 frames (version 2)
 * are not handled and therefore never tunnelled. */
static bool mac_parse(const uint8_t *p, uint8_t len, mac_hdr_t *h)
{
    if (len < 3) return false;
    memset(h, 0, sizeof(*h));
    h->fc       = (uint16_t)(p[0] | (p[1] << 8));
    h->seq      = p[2];
    h->dst_mode = FC_DST_MODE(h->fc);
    h->src_mode = FC_SRC_MODE(h->fc);
    if (FC_VERSION(h->fc) >= 2) return false;
    if (h->dst_mode == 1 || h->src_mode == 1) return false;   /* reserved */

    uint8_t off = 3;
    if (h->dst_mode != ADDR_NONE) {
        if (off + 2 > len) return false;
        h->dst_pan = (uint16_t)(p[off] | (p[off + 1] << 8));
        off += 2;
        if (h->dst_mode == ADDR_SHORT) {
            if (off + 2 > len) return false;
            h->dst_short = (uint16_t)(p[off] | (p[off + 1] << 8));
            off += 2;
        } else {
            if (off + 8 > len) return false;
            memcpy(h->dst_ext, &p[off], 8);
            off += 8;
        }
    }
    if (h->src_mode != ADDR_NONE) {
        if (!(h->fc & FC_PANID_COMP) || h->dst_mode == ADDR_NONE) {
            off += 2;                                   /* source PAN ID */
        }
        if (h->src_mode == ADDR_SHORT) {
            if (off + 2 > len) return false;
            h->src_short = (uint16_t)(p[off] | (p[off + 1] << 8));
        } else {
            if (off + 8 > len) return false;
            memcpy(h->src_ext, &p[off], 8);
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/*  State                                                               */
/* ------------------------------------------------------------------ */
typedef struct {
    ezb_radio_frame_t *frame;      /* stack TX buffer to complete, or NULL  */
    bool               ack_req;
    uint8_t            seq;
    uint8_t            channel;
    uint8_t            len;        /* PSDU length without FCS               */
    uint8_t            psdu[PSDU_MAX];
} tx_item_t;

static QueueHandle_t      s_txq;
static zb_vlink_send_fn_t s_send;
static volatile bool      s_link_up;

static portMUX_TYPE       s_peer_mux = portMUX_INITIALIZER_UNLOCKED;
static bool               s_peer_known;
static uint16_t           s_peer_short = 0xFFFE;
static uint8_t            s_peer_ext[8];
static bool               s_peer_ext_known;

static zb_vlink_stats_t   s_stats;

/* ------------------------------------------------------------------ */
/*  TX path – runs in the Zigbee task, lock held                        */
/* ------------------------------------------------------------------ */
/* s_peer_known means the peer reported itself as joined (HELLO).  Until then
 * unicasts must go over the air: a peer that is joining through us drops
 * tunnelled frames, so it would never get the network key. */
static bool frame_is_for_peer(const mac_hdr_t *h)
{
    bool hit = false;
    portENTER_CRITICAL(&s_peer_mux);
    if (h->dst_mode == ADDR_SHORT) {
        hit = s_peer_known && h->dst_short == s_peer_short;
    } else if (h->dst_mode == ADDR_EXT) {
        hit = s_peer_known && s_peer_ext_known &&
              memcmp(h->dst_ext, s_peer_ext, 8) == 0;
    }
    portEXIT_CRITICAL(&s_peer_mux);
    return hit;
}

ezb_err_t __wrap_ezb_plat_radio_transmit(ezb_radio_frame_t *frame)
{
    if (!s_txq || !s_link_up || !frame || frame->length <= FCS_LEN ||
        frame->length > EZB_RADIO_FRAME_MAX_SIZE || !ezb_bdb_dev_joined()) {
        return __real_ezb_plat_radio_transmit(frame);
    }

    uint8_t   len = (uint8_t)(frame->length - FCS_LEN);
    mac_hdr_t h;
    if (!mac_parse(frame->psdu, len, &h) || FC_TYPE(h.fc) != FC_TYPE_DATA) {
        return __real_ezb_plat_radio_transmit(frame);
    }

    bool bcast   = (h.dst_mode == ADDR_SHORT && h.dst_short == 0xFFFF);
    bool to_peer = !bcast && frame_is_for_peer(&h);
    if (!bcast && !to_peer) {
        return __real_ezb_plat_radio_transmit(frame);
    }

    tx_item_t item = {
        .frame   = to_peer ? frame : NULL,
        .ack_req = (h.fc & FC_ACK_REQ) != 0,
        .seq     = h.seq,
        .channel = frame->channel,
        .len     = len,
    };
    memcpy(item.psdu, frame->psdu, len);

    /* Never block here: we are inside the Zigbee main loop. */
    if (xQueueSend(s_txq, &item, 0) != pdTRUE) {
        s_stats.tx_queue_full++;
        return __real_ezb_plat_radio_transmit(frame);
    }

    if (bcast) {
        s_stats.tx_broadcast++;
        return __real_ezb_plat_radio_transmit(frame);   /* air as well */
    }

    /* Tunnel only: mimic the native port, completion follows from the
     * vlink TX task once the datagram has been handed to the IP stack. */
    s_stats.tx_unicast++;
    ezb_plat_radio_transmit_started(frame);
    return EZB_ERR_NONE;
}

/* ------------------------------------------------------------------ */
/*  TX task – sends datagrams, completes tunnel-only transmissions      */
/* ------------------------------------------------------------------ */
static void vlink_tx_task(void *pv)
{
    static uint8_t           ack_psdu[EZB_RADIO_FRAME_MIN_SIZE + 2];
    static ezb_radio_frame_t ack;
    tx_item_t                item;

    while (1) {
        if (xQueueReceive(s_txq, &item, portMAX_DELAY) != pdTRUE) continue;

        bool sent = s_send && s_send(item.psdu, item.len);
        if (!sent) s_stats.tx_fail++;

        if (!item.frame) continue;              /* broadcast copy: done */

        esp_zigbee_lock_acquire(portMAX_DELAY);
        if (sent && item.ack_req) {
            /* Synthesised Imm-Ack: FC = 0x0002 (type ACK), seq copied. */
            ack_psdu[0] = 0x02;
            ack_psdu[1] = 0x00;
            ack_psdu[2] = item.seq;
            memset(&ack, 0, sizeof(ack));
            ack.psdu              = ack_psdu;
            ack.length            = EZB_RADIO_FRAME_MIN_SIZE + FCS_LEN;  /* 5 */
            ack.channel           = item.channel;
            ack.info.rx.timestamp = (uint64_t)esp_timer_get_time();
            ack.info.rx.rssi      = VLINK_RSSI;
            ack.info.rx.lqi       = VLINK_LQI;
            ezb_plat_radio_transmit_done(item.frame, &ack, EZB_ERR_NONE);
        } else if (sent) {
            ezb_plat_radio_transmit_done(item.frame, NULL, EZB_ERR_NONE);
        } else {
            ezb_plat_radio_transmit_done(item.frame, NULL,
                item.ack_req ? EZB_ERR_MAC_NO_ACK : EZB_ERR_ABORT);
        }
        ezb_tasklet_signal_pending();
        esp_zigbee_lock_release();
    }
}

/* ------------------------------------------------------------------ */
/*  RX path – called from the transport RX task                        */
/* ------------------------------------------------------------------ */
void zb_vlink_rx(const uint8_t *psdu, uint8_t len)
{
    if (!psdu || len < 3 || len > PSDU_MAX) return;

    mac_hdr_t h;
    if (!mac_parse(psdu, len, &h) || FC_TYPE(h.fc) != FC_TYPE_DATA) {
        s_stats.rx_dropped++;
        return;
    }

    /* Everything arriving through the tunnel was sent by the peer: follow
     * address changes, but only HELLOs decide whether it has joined. */
    if (h.src_mode == ADDR_SHORT) {
        portENTER_CRITICAL(&s_peer_mux);
        if (s_peer_known) s_peer_short = h.src_short;
        portEXIT_CRITICAL(&s_peer_mux);
    }

    uint8_t buf[EZB_RADIO_FRAME_MAX_SIZE];
    memcpy(buf, psdu, len);
    buf[len] = buf[len + 1] = 0;                 /* FCS placeholder */

    esp_zigbee_lock_acquire(portMAX_DELAY);

    /* Same filtering the radio hardware would have applied. */
    bool accept = ezb_bdb_dev_joined();
    if (accept) {
        ezb_panid_t pan = ezb_nwk_get_panid();
        if (h.dst_mode == ADDR_SHORT) {
            accept = (h.dst_pan == pan || h.dst_pan == 0xFFFF) &&
                     (h.dst_short == 0xFFFF ||
                      h.dst_short == ezb_nwk_get_short_address());
        } else if (h.dst_mode == ADDR_EXT) {
            ezb_extaddr_t me;
            ezb_nwk_get_extended_address(&me);
            accept = (h.dst_pan == pan || h.dst_pan == 0xFFFF) &&
                     memcmp(h.dst_ext, me.u8, 8) == 0;
        } else {
            accept = false;
        }
    }

    if (accept) {
        ezb_radio_frame_t f;
        memset(&f, 0, sizeof(f));
        f.psdu              = buf;
        f.length            = (uint8_t)(len + FCS_LEN);
        f.channel           = ezb_nwk_get_current_channel();
        f.info.rx.timestamp = (uint64_t)esp_timer_get_time();
        f.info.rx.rssi      = VLINK_RSSI;
        f.info.rx.lqi       = VLINK_LQI;
        ezb_plat_radio_receive_done(&f, EZB_ERR_NONE);
        ezb_tasklet_signal_pending();
        s_stats.rx_injected++;
    } else {
        s_stats.rx_dropped++;
    }

    esp_zigbee_lock_release();

    if (!accept) {
        ESP_LOGD(TAG, "RX dropped: dst_mode=%u pan=0x%04x dst=0x%04x",
                 h.dst_mode, h.dst_pan, h.dst_short);
    }
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void zb_vlink_init(zb_vlink_send_fn_t send)
{
    if (s_txq) return;
    s_send = send;
    s_txq  = xQueueCreate(TXQ_LEN, sizeof(tx_item_t));
    configASSERT(s_txq);
    xTaskCreate(vlink_tx_task, "vlink_tx", TX_TASK_STACK, NULL, TX_TASK_PRIO, NULL);
    ESP_LOGI(TAG, "virtual link ready (waiting for peer)");
}

void zb_vlink_set_link_up(bool up)
{
    if (up != s_link_up) {
        ESP_LOGI(TAG, "link %s", up ? "UP" : "DOWN – frames go over the air only");
    }
    s_link_up = up;
}

bool zb_vlink_is_link_up(void)
{
    return s_link_up;
}

void zb_vlink_set_peer(uint16_t short_addr, const uint8_t ext_addr[8])
{
    bool known = (short_addr < 0xFFF8);
    bool changed;
    portENTER_CRITICAL(&s_peer_mux);
    changed = s_peer_known != known || s_peer_short != short_addr ||
              (ext_addr && (!s_peer_ext_known || memcmp(s_peer_ext, ext_addr, 8) != 0));
    s_peer_short = short_addr;
    s_peer_known = known;
    if (ext_addr) {
        memcpy(s_peer_ext, ext_addr, 8);
        s_peer_ext_known = true;
    }
    portEXIT_CRITICAL(&s_peer_mux);
    if (changed) {
        ESP_LOGI(TAG, "peer is 0x%04x", short_addr);
    }
}

bool zb_vlink_get_peer(uint16_t *short_addr)
{
    portENTER_CRITICAL(&s_peer_mux);
    bool known = s_peer_known;
    if (short_addr) *short_addr = s_peer_short;
    portEXIT_CRITICAL(&s_peer_mux);
    return known;
}

void zb_vlink_get_stats(zb_vlink_stats_t *out)
{
    if (out) *out = s_stats;
}
