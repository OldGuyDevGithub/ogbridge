#pragma once

/**
 * zb_vlink  –  Zigbee "virtual link" over an IP transport
 *
 * Makes the peer zigbridge appear to the local Zigbee stack as an ordinary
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

/** Transport send hook: send one PSDU (without FCS) to the peer.
 *  Called from the vlink TX task, may block briefly.  Return true on success. */
typedef bool (*zb_vlink_send_fn_t)(const uint8_t *psdu, uint8_t len);

typedef struct {
    uint32_t tx_unicast;     /**< frames sent to the peer only via the tunnel   */
    uint32_t tx_broadcast;   /**< broadcasts copied into the tunnel             */
    uint32_t tx_fail;        /**< tunnel send failures                          */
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

/** Hand a PSDU (without FCS) received from the peer to the local stack.
 *  Call from a normal task (takes the Zigbee lock), never from an ISR. */
void zb_vlink_rx(const uint8_t *psdu, uint8_t len);

void zb_vlink_get_stats(zb_vlink_stats_t *out);

#ifdef __cplusplus
}
#endif
