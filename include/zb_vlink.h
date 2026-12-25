// Copyright (c) 2026 OldGuyDevelopment

#pragma once

/**
 * zb_vlink  –  Zigbee "virtual link" over an IP transport
 *
 * Makes the peer OG Bridge appear to the local Zigbee stack as an ordinary
 * one-hop radio neighbour.  It hooks the radio platform API of
 * esp-zigbee-lib 2.x (link option -Wl,--wrap=ezb_plat_radio_transmit):
 *
 *   TX  MAC data frame addressed to the peer  -> sent via transport only;
 *       the stack immediately gets "transmitted + ACKed".
 *       MAC broadcast data frame              -> sent over the air AND via
 *                                                the transport.
 *       anything else                         -> over the air, unchanged.
 *
 *   RX  frame from the transport -> handed to the stack through
 *       ezb_plat_radio_receive_done() as if the local radio had received it.
 *
 * Routing, link status, route discovery and NWK security are all done by
 * the Zigbee stack itself; this module only moves MAC frames.
 */

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Transport send hook: accept one PSDU (without FCS) for delivery to the peer.
 *  Called from the vlink TX task.  Must return at once, the stack sends nothing
 *  else meanwhile.  Return false if the frame cannot be taken. */
typedef bool (*zb_vlink_send_fn_t)(const uint8_t *psdu, uint8_t len);

typedef struct {
    uint32_t tx_unicast;     /**< frames sent to the peer only via the tunnel   */
    uint32_t tx_broadcast;   /**< broadcasts copied into the tunnel             */
    uint32_t tx_fail;        /**< frames the transport did not take             */
    uint32_t tx_queue_full;  /**< frames that fell back to air (queue full)     */
    uint32_t rx_injected;    /**< frames handed to the stack                    */
    uint32_t rx_dropped;     /**< frames rejected by the address/PAN filter     */
} zb_vlink_stats_t;

/** Create the TX queue/task and register the transport.  Until this is
 *  called every frame goes over the air unchanged. */
void zb_vlink_init(zb_vlink_send_fn_t send);

/** Transport state: when false every frame goes over the air, so the stack
 *  sees normal link failures and repairs its routes. */
void zb_vlink_set_link_up(bool up);
bool zb_vlink_is_link_up(void);

/** Peer identity (from its HELLO messages). */
void zb_vlink_set_peer(uint16_t short_addr, const uint8_t ext_addr[8]);
bool zb_vlink_get_peer(uint16_t *short_addr);

/** Call on every sign of life from the peer.  The Zigbee stack drops a router,
 *  and all routes through it, after 45 s without its link status broadcast.
 *  After an outage of the tunnel it would take up to a minute until both know
 *  each other again; this puts the peer back into the neighbour table at once. */
void zb_vlink_keep_neighbour(void);

typedef struct {
    bool     peer_is_neighbour;
    uint8_t  peer_age;           /**< missed link status broadcasts of the peer */
    uint8_t  peer_cost;          /**< 0 = not usable                            */
    uint16_t coordinator_via;    /**< next hop to the coordinator, 0xFFFF = none */
} zb_vlink_nwk_state_t;

void zb_vlink_get_nwk_state(zb_vlink_nwk_state_t *out);

/** Hand a PSDU (without FCS) received from the peer to the local stack.
 *  Call from a normal task (takes the Zigbee lock), never from an ISR. */
void zb_vlink_rx(const uint8_t *psdu, uint8_t len);

void zb_vlink_get_stats(zb_vlink_stats_t *out);

#ifdef __cplusplus
}
#endif
