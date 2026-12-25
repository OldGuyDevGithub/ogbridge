// Copyright (c) 2026 OldGuyDevelopment

#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     peer_acks;      /**< the peer confirms frames (else: old firmware)  */
    uint32_t sent;           /**< frames sent with confirmation                  */
    uint32_t retries;        /**< repeated because no confirmation came in time  */
    uint32_t lost;           /**< given up after 10 s                            */
    uint32_t duplicates;     /**< received again and ignored                     */
    uint32_t slowest_ms;     /**< longest time until a frame was confirmed       */
    uint32_t mean_ms;        /**< time until a frame was confirmed, moving mean  */
    uint32_t queued;         /**< frames waiting right now                       */
    bool     trouble;        /**< we or the peer lost a frame in the last minute */
    uint32_t silent_ms;      /**< time since the last packet from the peer       */
} udp_comm_stats_t;

/**
 * Create the UDP socket, start the TX/RX/HELLO tasks and register the socket
 * as transport for the Zigbee virtual link (zb_vlink).
 *
 * Call after wifi_init() and zigbee_init(), in STA mode only.
 */
void udp_comm_init(void);

void udp_comm_get_stats(udp_comm_stats_t *out);

/** Test: drop this share of all packets, in both directions, for a while. */
void udp_comm_simulate_loss(uint8_t percent, uint32_t seconds);

#ifdef __cplusplus
}
#endif
