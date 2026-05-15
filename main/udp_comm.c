/**
 * udp_comm.c
 *
 * Bidirectional UDP tunnel between the two ESP32-C6 gateway nodes.
 *
 * Packet format (little-endian, packed):
 *
 *   Offset  Size  Field
 *   ──────  ────  ─────────────────────────────────────
 *      0      2   Magic  0x5A 0x42  ("ZB")
 *      2      2   src_short_addr
 *      4      1   src_ep
 *      5      2   dst_short_addr  (0xFFFF = broadcast)
 *      7      1   dst_ep
 *      8      2   cluster_id
 *     10      2   profile_id
 *     12      1   cmd_id
 *     13      1   direction
 *     14      2   payload_len
 *     16      N   payload  (max 256 bytes)
 *
 * TX: zigbee_driver calls s_tunnel_cb → udp_send_zigbee_frame()
 * RX: receive task → zigbee_inject_frame()
 *
 * The peer IP is read from NVS key "peer_ip" in namespace "zb_cfg".
 * If not set the TX path is silently skipped (frames still received).
 */

#include "udp_comm.h"
#include "zigbee_driver.h"
#include "wifi.h"
#include "led_status.h"
#define LOG_LOCAL_LEVEL ESP_LOG_DEBUG
#include "esp_log.h"
#include "nvs.h"
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdlib.h>

static const char *TAG = "UDP";

#define UDP_PORT        12345
#define MAX_PAYLOAD     256
#define HDR_SIZE        16   /* bytes before payload */

/* ZCL tunnel packet: magic "ZB" (0x5A 0x42) */
#define MAGIC_ZB_0      0x5A
#define MAGIC_ZB_1      0x42
/* Raw NWK tunnel packet: magic "ZR" (0x5A 0x52) */
#define MAGIC_ZR_0      0x5A
#define MAGIC_ZR_1      0x52
#define RAW_HDR_SIZE    10   /* bytes before nwk_data */

/* ------------------------------------------------------------------ */
/*  Packed ZCL tunnel header                                            */
/* ------------------------------------------------------------------ */
typedef struct __attribute__((packed)) {
    uint8_t  magic[2];
    uint16_t src_addr;
    uint8_t  src_ep;
    uint16_t dst_addr;
    uint8_t  dst_ep;
    uint16_t cluster_id;
    uint16_t profile_id;
    uint8_t  cmd_id;
    uint8_t  direction;
    uint16_t payload_len;
} tunnel_hdr_t;

_Static_assert(sizeof(tunnel_hdr_t) == HDR_SIZE,
               "tunnel_hdr_t size mismatch");

/* ------------------------------------------------------------------ */
/*  Packed raw NWK tunnel header                                        */
/* ------------------------------------------------------------------ */
typedef struct __attribute__((packed)) {
    uint8_t  magic[2];    /* "ZR" */
    uint16_t nwk_dst;     /* for routing decision on receive side */
    uint16_t nwk_src;     /* for dedup */
    uint8_t  nwk_seq;     /* for dedup */
    uint8_t  _pad;
    uint16_t nwk_len;     /* length of nwk_data[] that follows */
} raw_tunnel_hdr_t;

_Static_assert(sizeof(raw_tunnel_hdr_t) == RAW_HDR_SIZE,
               "raw_tunnel_hdr_t size mismatch");

#define MAX_NWK_LEN     124  /* must match zigbee_driver.c */

/* ------------------------------------------------------------------ */
/*  Raw-forward queue: Zigbee task enqueues, raw_fwd_task sends.       */
/*  No malloc, no network I/O in the Zigbee task critical path.        */
/* ------------------------------------------------------------------ */
typedef struct {
    uint16_t nwk_dst;
    uint16_t nwk_src;
    uint8_t  nwk_seq;
    uint8_t  _pad;
    uint16_t nwk_len;
    uint8_t  nwk_data[MAX_NWK_LEN];
} raw_fwd_t;

#define RAW_FWD_QUEUE_LEN  4
static QueueHandle_t s_raw_fwd_queue = NULL;

/* ------------------------------------------------------------------ */
/*  State                                                               */
/* ------------------------------------------------------------------ */
static int    s_sock    = -1;
static char   s_peer_ip[16] = { 0 };

/* ------------------------------------------------------------------ */
/*  ZCL tunnel callback registered with zigbee_driver                  */
/* ------------------------------------------------------------------ */
static void on_zigbee_frame(uint16_t src_addr, uint8_t  src_ep,
                            uint16_t dst_addr, uint8_t  dst_ep,
                            uint16_t cluster_id, uint16_t profile_id,
                            uint8_t  cmd_id,   uint8_t  direction,
                            const uint8_t *payload, uint16_t len)
{
    udp_send_zigbee_frame(src_addr, src_ep,
                          dst_addr, dst_ep,
                          cluster_id, profile_id,
                          cmd_id, direction,
                          payload, len);
}

/* ------------------------------------------------------------------ */
/*  Raw NWK tunnel callback – called from Zigbee task (high prio).     */
/*  Must NOT block or call socket APIs here.  Just enqueue and return. */
/* ------------------------------------------------------------------ */
static void on_raw_frame(const uint8_t *nwk_payload, uint16_t nwk_len,
                         uint16_t nwk_dst, uint16_t nwk_src, uint8_t nwk_seq)
{
    if (!s_raw_fwd_queue) return;
    if (s_peer_ip[0] == '\0') return;
    if (!wifi_sta_is_connected()) return;
    if (nwk_len > MAX_NWK_LEN) nwk_len = MAX_NWK_LEN;

    raw_fwd_t entry;
    entry.nwk_dst = nwk_dst;
    entry.nwk_src = nwk_src;
    entry.nwk_seq = nwk_seq;
    entry._pad    = 0;
    entry.nwk_len = nwk_len;
    memcpy(entry.nwk_data, nwk_payload, nwk_len);

    /* Non-blocking send: drop the frame if the queue is full (back-pressure). */
    if (xQueueSend(s_raw_fwd_queue, &entry, 0) != pdTRUE) {
        ESP_LOGD(TAG, "raw fwd queue full – frame dropped (0x%04x→0x%04x)",
                 nwk_src, nwk_dst);
    }
}

/* ------------------------------------------------------------------ */
/*  Raw-forward task – drains s_raw_fwd_queue and calls sendto().      */
/*  Runs at priority 3 (below UDP RX and Zigbee) so it never starves   */
/*  the WiFi stack.                                                     */
/* ------------------------------------------------------------------ */
static void raw_fwd_task(void *pv)
{
    uint8_t pkt[RAW_HDR_SIZE + MAX_NWK_LEN];
    raw_fwd_t entry;

    struct sockaddr_in dest = {
        .sin_family = AF_INET,
        .sin_port   = htons(UDP_PORT),
    };

    while (1) {
        /* Block until a frame arrives or WiFi drops */
        if (xQueueReceive(s_raw_fwd_queue, &entry, pdMS_TO_TICKS(500)) != pdTRUE)
            continue;

        if (s_sock < 0 || !wifi_sta_is_connected()) continue;

        dest.sin_addr.s_addr = inet_addr(s_peer_ip);

        raw_tunnel_hdr_t *hdr = (raw_tunnel_hdr_t *)pkt;
        hdr->magic[0] = MAGIC_ZR_0;
        hdr->magic[1] = MAGIC_ZR_1;
        hdr->nwk_dst  = entry.nwk_dst;
        hdr->nwk_src  = entry.nwk_src;
        hdr->nwk_seq  = entry.nwk_seq;
        hdr->_pad     = 0;
        hdr->nwk_len  = entry.nwk_len;
        memcpy(pkt + RAW_HDR_SIZE, entry.nwk_data, entry.nwk_len);

        int total = (int)(RAW_HDR_SIZE + entry.nwk_len);
        int sent  = sendto(s_sock, pkt, total, 0,
                           (struct sockaddr *)&dest, sizeof(dest));
        if (sent < 0 && errno == ENOMEM) {
            /* lwIP pbuf pool momentarily exhausted – wait for a TX slot
             * to free up and retry once before giving up. */
            vTaskDelay(pdMS_TO_TICKS(20));
            sent = sendto(s_sock, pkt, total, 0,
                          (struct sockaddr *)&dest, sizeof(dest));
        }
        if (sent < 0) {
            ESP_LOGD(TAG, "raw fwd sendto errno %d", errno);
        } else {
            ESP_LOGD(TAG, "TX ZR → %s  0x%04x→0x%04x  seq=%u  %d B",
                     s_peer_ip, entry.nwk_src, entry.nwk_dst, entry.nwk_seq, sent);
        }
    }
}

/* ------------------------------------------------------------------ */
/*  TX                                                                  */
/* ------------------------------------------------------------------ */
void udp_send_zigbee_frame(uint16_t src_addr, uint8_t  src_ep,
                           uint16_t dst_addr, uint8_t  dst_ep,
                           uint16_t cluster_id, uint16_t profile_id,
                           uint8_t  cmd_id,   uint8_t  direction,
                           const uint8_t *payload, uint16_t payload_len)
{
    if (s_sock < 0 || s_peer_ip[0] == '\0') return;
    if (!wifi_sta_is_connected()) return;
    if (payload_len > MAX_PAYLOAD) payload_len = MAX_PAYLOAD;

    /* Build packet */
    size_t total = sizeof(tunnel_hdr_t) + payload_len;
    uint8_t *pkt = malloc(total);
    if (!pkt) {
        ESP_LOGE(TAG, "TX malloc failed");
        return;
    }

    tunnel_hdr_t *hdr = (tunnel_hdr_t *)pkt;
    hdr->magic[0]   = MAGIC_ZB_0;
    hdr->magic[1]   = MAGIC_ZB_1;
    hdr->src_addr   = src_addr;
    hdr->src_ep     = src_ep;
    hdr->dst_addr   = dst_addr;
    hdr->dst_ep     = dst_ep;
    hdr->cluster_id = cluster_id;
    hdr->profile_id = profile_id;
    hdr->cmd_id     = cmd_id;
    hdr->direction  = direction;
    hdr->payload_len = payload_len;
    if (payload_len > 0) {
        memcpy(pkt + sizeof(tunnel_hdr_t), payload, payload_len);
    }

    struct sockaddr_in dest = {
        .sin_family = AF_INET,
        .sin_port   = htons(UDP_PORT),
    };
    dest.sin_addr.s_addr = inet_addr(s_peer_ip);

    int sent = sendto(s_sock, pkt, (int)total, 0,
                      (struct sockaddr *)&dest, sizeof(dest));
    if (sent < 0) {
        ESP_LOGW(TAG, "sendto failed: errno %d", errno);
    } else {
        ESP_LOGD(TAG, "TX → %s  cluster=0x%04x  cmd=0x%02x  %d B",
                 s_peer_ip, cluster_id, cmd_id, sent);
        led_status_flash();
    }
    free(pkt);
}

/* ------------------------------------------------------------------ */
/*  RX task                                                             */
/* ------------------------------------------------------------------ */
static void udp_rx_task(void *pv)
{
    /* Buffer must fit either a ZCL packet or a raw NWK packet */
    uint8_t rx_buf[sizeof(tunnel_hdr_t) + MAX_PAYLOAD];
    _Static_assert(RAW_HDR_SIZE + MAX_NWK_LEN <= sizeof(tunnel_hdr_t) + MAX_PAYLOAD,
                   "rx_buf too small for ZR packet");

    while (1) {
        /* Wait until WiFi is connected before receiving */
        if (!wifi_sta_is_connected()) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        struct sockaddr_in src_addr;
        socklen_t src_len = sizeof(src_addr);
        int len = recvfrom(s_sock, rx_buf, sizeof(rx_buf), 0,
                           (struct sockaddr *)&src_addr, &src_len);
        if (len < 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (len < 2) {
            ESP_LOGW(TAG, "RX packet too short (%d B)", len);
            continue;
        }
        /* Dispatch by magic bytes */
        if (rx_buf[0] == MAGIC_ZB_0 && rx_buf[1] == MAGIC_ZB_1) {
            /* ── ZCL frame ───────────────────────────────────────── */
            if (len < (int)sizeof(tunnel_hdr_t)) {
                ESP_LOGW(TAG, "ZB packet too short (%d B)", len);
                continue;
            }
            tunnel_hdr_t *hdr = (tunnel_hdr_t *)rx_buf;
            uint16_t plen = hdr->payload_len;
            if (plen > MAX_PAYLOAD || (int)(sizeof(tunnel_hdr_t) + plen) > len) {
                ESP_LOGW(TAG, "ZB payload_len %u out of range", plen);
                continue;
            }
            char peer_str[16];
            inet_ntoa_r(src_addr.sin_addr, peer_str, sizeof(peer_str));
            ESP_LOGD(TAG, "RX ZB ← %s  cluster=0x%04x  cmd=0x%02x  %u B",
                     peer_str, hdr->cluster_id, hdr->cmd_id, plen);
            led_status_flash();
            zigbee_inject_frame(hdr->src_addr, hdr->src_ep,
                                hdr->dst_addr, hdr->dst_ep,
                                hdr->cluster_id, hdr->profile_id,
                                hdr->cmd_id,    hdr->direction,
                                rx_buf + sizeof(tunnel_hdr_t), plen);

        } else if (rx_buf[0] == MAGIC_ZR_0 && rx_buf[1] == MAGIC_ZR_1) {
            /* ── Raw NWK frame ───────────────────────────────────── */
            if (len < (int)RAW_HDR_SIZE) {
                ESP_LOGW(TAG, "ZR packet too short (%d B)", len);
                continue;
            }
            raw_tunnel_hdr_t *rhdr = (raw_tunnel_hdr_t *)rx_buf;
            uint16_t nwk_len = rhdr->nwk_len;
            if (nwk_len > MAX_NWK_LEN || (int)(RAW_HDR_SIZE + nwk_len) > len) {
                ESP_LOGW(TAG, "ZR nwk_len %u out of range", nwk_len);
                continue;
            }
            char peer_str2[16];
            inet_ntoa_r(src_addr.sin_addr, peer_str2, sizeof(peer_str2));
            ESP_LOGD(TAG, "RX ZR ← %s  0x%04x→0x%04x  seq=%u  %u B",
                     peer_str2, rhdr->nwk_src, rhdr->nwk_dst,
                     rhdr->nwk_seq, nwk_len);
            led_status_flash();
            zigbee_inject_raw_frame(rx_buf + RAW_HDR_SIZE, nwk_len, rhdr->nwk_dst);

        } else {
            ESP_LOGW(TAG, "RX unknown magic 0x%02x%02x – ignored",
                     rx_buf[0], rx_buf[1]);
            continue;
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void udp_comm_init(void)
{
    /* Read peer IP from NVS */
    nvs_handle_t nvs_h;
    if (nvs_open("zb_cfg", NVS_READONLY, &nvs_h) == ESP_OK) {
        size_t len = sizeof(s_peer_ip);
        nvs_get_str(nvs_h, "peer_ip", s_peer_ip, &len);
        nvs_close(nvs_h);
    }
    if (s_peer_ip[0]) {
        ESP_LOGI(TAG, "Peer IP: %s", s_peer_ip);
    } else {
        ESP_LOGW(TAG, "No peer IP configured – TX disabled until saved via web UI");
    }

    /* Create UDP socket (bound for RX, also used for TX) */
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_sock < 0) {
        ESP_LOGE(TAG, "socket() failed: errno %d", errno);
        return;
    }

    struct sockaddr_in local = {
        .sin_family      = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port        = htons(UDP_PORT),
    };
    if (bind(s_sock, (struct sockaddr *)&local, sizeof(local)) < 0) {
        ESP_LOGE(TAG, "bind() failed: errno %d", errno);
        close(s_sock);
        s_sock = -1;
        return;
    }

    /* Set socket receive timeout so the task can check wifi state */
    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(s_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    /* Wire up Zigbee → UDP callbacks (ZCL and raw NWK) */
    zigbee_set_tunnel_callback(on_zigbee_frame);
    zigbee_set_raw_tunnel_callback(on_raw_frame);

    /* Raw-forward queue: Zigbee task enqueues, raw_fwd_task sends. */
    s_raw_fwd_queue = xQueueCreate(RAW_FWD_QUEUE_LEN, sizeof(raw_fwd_t));
    configASSERT(s_raw_fwd_queue);

    /* Start tasks – raw_fwd at prio 3 (below udp_rx=4, zigbee=5) */
    xTaskCreate(udp_rx_task,  "udp_rx",   4096, NULL, 4, NULL);
    xTaskCreate(raw_fwd_task, "raw_fwd",  4096, NULL, 3, NULL);
    ESP_LOGI(TAG, "UDP comm ready on port %d", UDP_PORT);
}
