// Copyright (c) 2026 OldGuyDevelopment

/**
 * udp_comm.c  –  UDP transport for the Zigbee virtual link
 *
 * Packet format (little-endian):
 *
 *   Offset  Size  Field
 *      0      2   Magic "ZL" (0x5A 0x4C)
 *      2      1   Protocol version (1)
 *      3      1   Type: 1 = FRAME, 2 = HELLO, 3 = FRAME_SEQ, 4 = ACK
 *
 *   FRAME  4      1   PSDU length N (without FCS, 3..125)
 *          5      N   IEEE 802.15.4 PSDU without FCS
 *
 *   FRAME_SEQ  4  4   Session: random number of the sender, new on each boot
 *          8      2   Sequence number, +1 per frame
 *         10      1   PSDU length N
 *         11      N   PSDU
 *
 *   ACK    4      4   Session and
 *          8      2   sequence number of the frame received
 *
 *   HELLO  4      2   Sender's NWK short address (0xFFFE = not joined)
 *          6      8   Sender's IEEE address (little-endian)
 *         14      2   PAN ID
 *         16      1   Channel
 *         17      1   Joined (0/1)
 *         18      1   Features: bit 0 = understands FRAME_SEQ and ACK
 *                     (firmware before 2026-12-25 ends at 17 and ignores more)
 *
 * Delivery: one frame at a time is sent and repeated until the peer confirms
 * it, for at most FRAME_LIFETIME_US.  The order must not change: the Zigbee
 * stack takes a frame that was overtaken by a later one for a replay attack
 * and drops it.  A peer without this feature gets plain FRAMEs, sent once.
 *
 * Only datagrams whose source IP equals the configured peer IP are accepted.
 * The link counts as UP while HELLOs (or frames) from the peer keep arriving.
 *
 * The peer IP is read from NVS key "peer_ip" in namespace "zb_cfg".
 */

#include "udp_comm.h"
#include "bridge_status.h"
#include "mac_frame.h"
#include "zb_vlink.h"
#include "zigbee_driver.h"
#include "wifi.h"
#include "led_status.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "UDP";

#define UDP_PORT          12345
#define MAGIC_0           0x5A
#define MAGIC_1           0x4C
#define PROTO_VERSION     1
#define TYPE_FRAME        1
#define TYPE_HELLO        2
#define TYPE_FRAME_SEQ    3
#define TYPE_ACK          4
#define HDR_LEN           4
#define HELLO_LEN         (HDR_LEN + 14)         /* without the features byte */
#define SEQ_HDR_LEN       (HDR_LEN + 7)
#define ACK_LEN           (HDR_LEN + 6)
#define FEATURE_ACK       0x01
#define FLAG_LOSING       0x02                   /* the sender lost frames just now */
#define PSDU_MAX          125
#define PKT_MAX           (SEQ_HDR_LEN + PSDU_MAX)

#define HELLO_PERIOD_MS   3000
/* Below the 45 s after which the Zigbee stack gives up a silent neighbour */
#define LINK_TIMEOUT_US   (30LL * 1000 * 1000)

/* A command or alarm that is a few seconds late is better than none, but a
 * light must not switch a minute later. */
#define FRAME_LIFETIME_US (10LL * 1000 * 1000)
#define RETRY_FIRST_MS    50                     /* a round trip takes 5-20 ms */
#define RETRY_MAX_MS      400
#define OUT_QUEUE_LEN     40
#define TROUBLE_US        (60LL * 1000 * 1000)   /* a lost frame counts this long */

static int                s_sock = -1;
static char               s_peer_ip[16];
static struct sockaddr_in s_peer;
static volatile int64_t   s_last_rx_us;

typedef struct {
    int64_t queued_us;
    uint8_t len;
    uint8_t psdu[PSDU_MAX];
} out_frame_t;

static QueueHandle_t      s_outq;
static TaskHandle_t       s_tx_task;
static uint32_t           s_session;             /* ours */
static volatile bool      s_peer_acks;
static volatile bool      s_peer_losing;
static volatile int64_t   s_last_lost_us;        /* 0 = never */
static udp_comm_stats_t   s_stats;

/* Loss simulation for tests */
static volatile uint8_t   s_loss_percent;
static volatile int64_t   s_loss_until_us;

/* ------------------------------------------------------------------ */
/*  Link state                                                          */
/* ------------------------------------------------------------------ */
/* WiFi reconnecting does not count as down at once: that usually takes a few
 * seconds, and frames wait for it in the queue. */
static void update_link_state(void)
{
    bool up = s_last_rx_us != 0 &&
              (esp_timer_get_time() - s_last_rx_us) < LINK_TIMEOUT_US;
    zb_vlink_set_link_up(up);
}

/* ------------------------------------------------------------------ */
/*  TX                                                                  */
/* ------------------------------------------------------------------ */
static bool simulate_loss(void)
{
    uint8_t percent = s_loss_percent;
    return percent && esp_timer_get_time() < s_loss_until_us &&
           esp_random() % 100 < percent;
}

static bool send_pkt(const uint8_t *pkt, size_t len)
{
    if (s_sock < 0 || !wifi_sta_is_connected()) return false;
    if (simulate_loss()) return true;
    int sent = sendto(s_sock, pkt, len, 0, (struct sockaddr *)&s_peer, sizeof(s_peer));
    if (sent < 0 && errno == ENOMEM) {
        vTaskDelay(pdMS_TO_TICKS(5));      /* lwIP buffers momentarily full */
        sent = sendto(s_sock, pkt, len, 0, (struct sockaddr *)&s_peer, sizeof(s_peer));
    }
    if (sent < 0) {
        ESP_LOGD(TAG, "sendto errno %d", errno);
        return false;
    }
    return true;
}

static void put_header(uint8_t *pkt, uint8_t type)
{
    pkt[0] = MAGIC_0;
    pkt[1] = MAGIC_1;
    pkt[2] = PROTO_VERSION;
    pkt[3] = type;
}

/* zb_vlink transport hook (called from the vlink TX task): accept a frame
 * for delivery.  Must not block, the stack waits for the result. */
static bool link_send_frame(const uint8_t *psdu, uint8_t len)
{
    if (len < 3 || len > PSDU_MAX) return false;
    out_frame_t f = { .queued_us = esp_timer_get_time(), .len = len };
    memcpy(f.psdu, psdu, len);
    return xQueueSend(s_outq, &f, 0) == pdTRUE;
}

/* Wait until the peer confirmed frame seq.  The RX task notifies us. */
static bool wait_for_ack(uint16_t seq, uint32_t ms)
{
    TickType_t start = xTaskGetTickCount(), limit = pdMS_TO_TICKS(ms), used = 0;
    while (used < limit) {
        uint32_t got;
        if (xTaskNotifyWait(0, 0, &got, limit - used) == pdTRUE && got == seq) return true;
        used = xTaskGetTickCount() - start;
    }
    return false;
}

static uint32_t s_mean_ms_x16;

static bool deliver(const out_frame_t *f, uint16_t seq)
{
    uint8_t pkt[PKT_MAX];
    put_header(pkt, TYPE_FRAME_SEQ);
    memcpy(&pkt[4], &s_session, 4);
    pkt[8]  = (uint8_t)(seq & 0xFF);
    pkt[9]  = (uint8_t)(seq >> 8);
    pkt[10] = f->len;
    memcpy(&pkt[SEQ_HDR_LEN], f->psdu, f->len);

    uint32_t wait_ms = RETRY_FIRST_MS;
    for (int attempt = 0; esp_timer_get_time() - f->queued_us < FRAME_LIFETIME_US; attempt++) {
        if (attempt) s_stats.retries++;
        send_pkt(pkt, SEQ_HDR_LEN + f->len);
        if (wait_for_ack(seq, wait_ms)) {
            uint32_t took_ms = (uint32_t)((esp_timer_get_time() - f->queued_us) / 1000);
            if (took_ms > s_stats.slowest_ms) s_stats.slowest_ms = took_ms;
            s_mean_ms_x16 += took_ms - s_mean_ms_x16 / 16;
            return true;
        }
        wait_ms = wait_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : wait_ms * 2;
    }
    return false;
}

static void send_once(const out_frame_t *f)
{
    uint8_t pkt[PKT_MAX];
    put_header(pkt, TYPE_FRAME);
    pkt[4] = f->len;
    memcpy(&pkt[5], f->psdu, f->len);
    send_pkt(pkt, HDR_LEN + 1u + f->len);
}

static void report_delivered(const out_frame_t *f)
{
    mac_hdr_t h;
    if (mac_parse(f->psdu, f->len, &h)) bridge_status_frame_delivered(&h, f->psdu, f->len);
}

static bool losing_frames(void)
{
    int64_t t = s_last_lost_us;
    return t && esp_timer_get_time() - t < TROUBLE_US;
}

static void udp_tx_task(void *pv)
{
    out_frame_t f;
    uint16_t    seq = 0;
    bool        peer_answers = true;

    while (1) {
        if (xQueueReceive(s_outq, &f, portMAX_DELAY) != pdTRUE) continue;
        led_status_flash();
        if (!s_peer_acks) {
            send_once(&f);
            report_delivered(&f);           /* unknown, assume it arrived */
            continue;
        }
        s_stats.sent++;
        bool delivered = deliver(&f, ++seq);
        if (delivered) {
            report_delivered(&f);
        } else {
            s_stats.lost++;
            s_last_lost_us = esp_timer_get_time();
        }
        if (delivered != peer_answers) {        /* one line per outage */
            peer_answers = delivered;
            if (delivered) ESP_LOGI(TAG, "Peer confirms again, %" PRIu32 " frames lost so far", s_stats.lost);
            else           ESP_LOGW(TAG, "Peer did not confirm a frame for %d s",
                                    (int)(FRAME_LIFETIME_US / 1000000));
        }
    }
}

static void send_hello(void)
{
    zigbee_status_t st;
    if (!zigbee_get_status(&st)) return;

    uint16_t short_addr = st.joined ? st.short_addr : 0xFFFE;
    uint8_t  pkt[HELLO_LEN + 1];
    put_header(pkt, TYPE_HELLO);
    pkt[4]  = (uint8_t)(short_addr & 0xFF);
    pkt[5]  = (uint8_t)(short_addr >> 8);
    memcpy(&pkt[6], st.ext_addr, 8);
    pkt[14] = (uint8_t)(st.pan_id & 0xFF);
    pkt[15] = (uint8_t)(st.pan_id >> 8);
    pkt[16] = st.channel;
    pkt[17] = st.joined ? 1 : 0;
    pkt[18] = FEATURE_ACK | (losing_frames() ? FLAG_LOSING : 0);
    send_pkt(pkt, sizeof(pkt));
}

static void hello_task(void *pv)
{
    while (1) {
        send_hello();
        update_link_state();
        vTaskDelay(pdMS_TO_TICKS(HELLO_PERIOD_MS));
    }
}

/* ------------------------------------------------------------------ */
/*  RX                                                                  */
/* ------------------------------------------------------------------ */
static void handle_hello(const uint8_t *p, int len)
{
    if (len < HELLO_LEN) return;
    uint16_t peer_short = (uint16_t)(p[4] | (p[5] << 8));
    uint16_t peer_pan   = (uint16_t)(p[14] | (p[15] << 8));
    uint8_t  peer_ch    = p[16];
    bool     peer_join  = p[17] != 0;

    bool acks = len > HELLO_LEN && (p[18] & FEATURE_ACK);
    if (acks != s_peer_acks) {
        s_peer_acks = acks;
        ESP_LOGI(TAG, "Peer %s", acks ? "confirms frames" : "has old firmware, frames are sent once");
    }

    s_peer_losing = len > HELLO_LEN && (p[18] & FLAG_LOSING);

    zb_vlink_set_peer(peer_join ? peer_short : 0xFFFE, &p[6]);
    zb_vlink_keep_neighbour();

    static bool s_warned;
    zigbee_status_t me;
    if (peer_join && zigbee_get_status(&me) && me.joined &&
        (me.pan_id != peer_pan || me.channel != peer_ch)) {
        if (!s_warned) {
            ESP_LOGW(TAG, "Peer is on PAN 0x%04x ch %u, we are on PAN 0x%04x ch %u "
                          "– both must join the same network",
                     peer_pan, peer_ch, me.pan_id, me.channel);
            s_warned = true;
        }
    } else {
        s_warned = false;
    }
}

/* Confirm a frame and tell whether it is new.  Repeated frames are confirmed
 * again: the first confirmation may have got lost. */
static bool accept_seq(const uint8_t *p)
{
    static bool     s_known;
    static uint32_t s_peer_session;
    static uint16_t s_last_seq;

    uint8_t ack[ACK_LEN];
    put_header(ack, TYPE_ACK);
    memcpy(&ack[4], &p[4], 6);
    send_pkt(ack, sizeof(ack));

    uint32_t session;
    memcpy(&session, &p[4], 4);
    uint16_t seq = (uint16_t)(p[8] | (p[9] << 8));
    if (s_known && session == s_peer_session && (int16_t)(seq - s_last_seq) <= 0) {
        s_stats.duplicates++;
        return false;
    }
    s_known        = true;
    s_peer_session = session;
    s_last_seq     = seq;
    return true;
}

static void handle_ack(const uint8_t *p)
{
    if (memcmp(&p[4], &s_session, 4) != 0) return;
    xTaskNotify(s_tx_task, (uint32_t)(p[8] | (p[9] << 8)), eSetValueWithOverwrite);
}

static void udp_rx_task(void *pv)
{
    uint8_t buf[PKT_MAX + 16];
    uint32_t foreign = 0;

    while (1) {
        if (!wifi_sta_is_connected()) {
            update_link_state();
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        struct sockaddr_in src;
        socklen_t src_len = sizeof(src);
        int len = recvfrom(s_sock, buf, sizeof(buf), 0, (struct sockaddr *)&src, &src_len);
        if (len < 0) {                         /* timeout (1 s) or error */
            update_link_state();
            continue;
        }

        /* Accept only the configured peer. */
        if (src.sin_addr.s_addr != s_peer.sin_addr.s_addr) {
            if ((foreign++ % 50) == 0) {
                char ip[16];
                inet_ntoa_r(src.sin_addr, ip, sizeof(ip));
                ESP_LOGW(TAG, "Ignoring datagram from %s (not the peer)", ip);
            }
            continue;
        }
        if (len < HDR_LEN || buf[0] != MAGIC_0 || buf[1] != MAGIC_1 ||
            buf[2] != PROTO_VERSION) {
            ESP_LOGW(TAG, "Bad packet from peer (%d B) – firmware versions differ?", len);
            continue;
        }
        if (simulate_loss()) continue;

        s_last_rx_us = esp_timer_get_time();
        update_link_state();

        switch (buf[3]) {
        case TYPE_FRAME: {
            uint8_t n = buf[4];
            if (len < HDR_LEN + 1 || n < 3 || n > PSDU_MAX || HDR_LEN + 1 + n > len) {
                ESP_LOGW(TAG, "Malformed FRAME (%d B)", len);
                break;
            }
            led_status_flash();
            zb_vlink_rx(&buf[5], n);
            break;
        }
        case TYPE_FRAME_SEQ: {
            uint8_t n = buf[10];
            if (len < SEQ_HDR_LEN || n < 3 || n > PSDU_MAX || SEQ_HDR_LEN + n > len) {
                ESP_LOGW(TAG, "Malformed FRAME_SEQ (%d B)", len);
                break;
            }
            /* Not confirmed, so the peer repeats it, and drops the link if we
             * have no Zigbee for longer. */
            if (!zigbee_is_running()) break;
            if (!accept_seq(buf)) break;
            led_status_flash();
            zb_vlink_rx(&buf[SEQ_HDR_LEN], n);
            break;
        }
        case TYPE_ACK:
            if (len >= ACK_LEN) handle_ack(buf);
            break;
        case TYPE_HELLO:
            handle_hello(buf, len);
            break;
        default:
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void udp_comm_init(void)
{
    nvs_handle_t h;
    if (nvs_open("zb_cfg", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_peer_ip);
        nvs_get_str(h, "peer_ip", s_peer_ip, &len);
        nvs_close(h);
    }

    memset(&s_peer, 0, sizeof(s_peer));
    s_peer.sin_family = AF_INET;
    s_peer.sin_port   = htons(UDP_PORT);
    if (s_peer_ip[0] == '\0' || inet_pton(AF_INET, s_peer_ip, &s_peer.sin_addr) != 1 ||
        s_peer.sin_addr.s_addr == htonl(INADDR_ANY) ||
        s_peer.sin_addr.s_addr == htonl(INADDR_BROADCAST)) {
        ESP_LOGW(TAG, "No valid peer IP configured ('%s') – virtual link disabled", s_peer_ip);
        return;
    }
    ESP_LOGI(TAG, "Peer IP: %s", s_peer_ip);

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
    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(s_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    s_session = esp_random();
    s_outq    = xQueueCreate(OUT_QUEUE_LEN, sizeof(out_frame_t));
    configASSERT(s_outq);
    xTaskCreate(udp_tx_task, "udp_tx", 4096, NULL, 5, &s_tx_task);

    zb_vlink_init(link_send_frame);

    /* The Zigbee stack processes a tunnelled frame inside this task.  With the
     * external radio, queueing a frame for a sleepy child sends a request to the
     * radio, which alone takes 4.5 KB of stack: 4096 crashed on every join. */
    xTaskCreate(udp_rx_task, "udp_rx", 10240, NULL, 5, NULL);
    xTaskCreate(hello_task,  "udp_hello", 3072, NULL, 3, NULL);
    ESP_LOGI(TAG, "Virtual link transport on UDP port %d", UDP_PORT);
}

void udp_comm_get_stats(udp_comm_stats_t *out)
{
    *out = s_stats;
    out->peer_acks = s_peer_acks;
    out->mean_ms   = s_mean_ms_x16 / 16;
    out->trouble   = losing_frames() || s_peer_losing;
    out->queued    = s_outq ? (uint32_t)uxQueueMessagesWaiting(s_outq) : 0;
    out->silent_ms = s_last_rx_us ? (uint32_t)((esp_timer_get_time() - s_last_rx_us) / 1000)
                                  : UINT32_MAX;
}

void udp_comm_simulate_loss(uint8_t percent, uint32_t seconds)
{
    s_loss_until_us = esp_timer_get_time() + (int64_t)seconds * 1000000;
    s_loss_percent  = percent;
    ESP_LOGW(TAG, "Test: dropping %u %% of all packets for %" PRIu32 " s", percent, seconds);
}
