/**
 * udp_comm.c  –  UDP transport for the Zigbee virtual link
 *
 * Packet format (little-endian):
 *
 *   Offset  Size  Field
 *      0      2   Magic "ZL" (0x5A 0x4C)
 *      2      1   Protocol version (1)
 *      3      1   Type: 1 = FRAME, 2 = HELLO
 *
 *   FRAME  4      1   PSDU length N (without FCS, 3..125)
 *          5      N   IEEE 802.15.4 PSDU without FCS
 *
 *   HELLO  4      2   Sender's NWK short address (0xFFFE = not joined)
 *          6      8   Sender's IEEE address (little-endian)
 *         14      2   PAN ID
 *         16      1   Channel
 *         17      1   Joined (0/1)
 *
 * Only datagrams whose source IP equals the configured peer IP are accepted.
 * The link counts as UP while HELLOs (or frames) from the peer keep arriving.
 *
 * The peer IP is read from NVS key "peer_ip" in namespace "zb_cfg".
 */

#include "udp_comm.h"
#include "zb_vlink.h"
#include "zigbee_driver.h"
#include "wifi.h"
#include "led_status.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "UDP";

#define UDP_PORT          12345
#define MAGIC_0           0x5A
#define MAGIC_1           0x4C
#define PROTO_VERSION     1
#define TYPE_FRAME        1
#define TYPE_HELLO        2
#define HDR_LEN           4
#define HELLO_LEN         (HDR_LEN + 14)
#define PSDU_MAX          125
#define PKT_MAX           (HDR_LEN + 1 + PSDU_MAX)

#define HELLO_PERIOD_MS   5000
#define LINK_TIMEOUT_US   (20LL * 1000 * 1000)   /* 4 missed HELLOs */

static int                s_sock = -1;
static char               s_peer_ip[16];
static struct sockaddr_in s_peer;
static volatile int64_t   s_last_rx_us;

/* ------------------------------------------------------------------ */
/*  Link state                                                          */
/* ------------------------------------------------------------------ */
static void update_link_state(void)
{
    bool up = wifi_sta_is_connected() &&
              s_last_rx_us != 0 &&
              (esp_timer_get_time() - s_last_rx_us) < LINK_TIMEOUT_US;
    zb_vlink_set_link_up(up);
}

/* ------------------------------------------------------------------ */
/*  TX                                                                  */
/* ------------------------------------------------------------------ */
static bool send_pkt(const uint8_t *pkt, size_t len)
{
    if (s_sock < 0 || !wifi_sta_is_connected()) return false;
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

/* zb_vlink transport hook (called from the vlink TX task) */
static bool link_send_frame(const uint8_t *psdu, uint8_t len)
{
    if (len < 3 || len > PSDU_MAX) return false;
    uint8_t pkt[PKT_MAX];
    pkt[0] = MAGIC_0;
    pkt[1] = MAGIC_1;
    pkt[2] = PROTO_VERSION;
    pkt[3] = TYPE_FRAME;
    pkt[4] = len;
    memcpy(&pkt[5], psdu, len);
    bool ok = send_pkt(pkt, HDR_LEN + 1u + len);
    if (ok) led_status_flash();
    return ok;
}

static void send_hello(void)
{
    zigbee_status_t st;
    if (!zigbee_get_status(&st)) return;

    uint16_t short_addr = st.joined ? st.short_addr : 0xFFFE;
    uint8_t  pkt[HELLO_LEN];
    pkt[0]  = MAGIC_0;
    pkt[1]  = MAGIC_1;
    pkt[2]  = PROTO_VERSION;
    pkt[3]  = TYPE_HELLO;
    pkt[4]  = (uint8_t)(short_addr & 0xFF);
    pkt[5]  = (uint8_t)(short_addr >> 8);
    memcpy(&pkt[6], st.ext_addr, 8);
    pkt[14] = (uint8_t)(st.pan_id & 0xFF);
    pkt[15] = (uint8_t)(st.pan_id >> 8);
    pkt[16] = st.channel;
    pkt[17] = st.joined ? 1 : 0;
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

    zb_vlink_set_peer(peer_join ? peer_short : 0xFFFE, &p[6]);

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

    zb_vlink_init(link_send_frame);

    /* The Zigbee stack processes a tunnelled frame inside this task.  With the
     * external radio, queueing a frame for a sleepy child sends a request to the
     * H2, which alone takes 4.5 KB of stack: 4096 crashed on every join. */
    xTaskCreate(udp_rx_task, "udp_rx", 10240, NULL, 5, NULL);
    xTaskCreate(hello_task,  "udp_hello", 3072, NULL, 3, NULL);
    ESP_LOGI(TAG, "Virtual link transport on UDP port %d", UDP_PORT);
}
