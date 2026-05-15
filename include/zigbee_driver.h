#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Called whenever a ZCL frame is received that should be forwarded to the
 * peer ESP via the WiFi tunnel.
 *
 * @param src_addr   Zigbee short address of the originating device
 * @param src_ep     Source endpoint
 * @param dst_addr   Intended destination short address (0xFFFF = broadcast)
 * @param dst_ep     Destination endpoint
 * @param cluster_id ZCL cluster ID
 * @param profile_id ZCL profile ID
 * @param cmd_id     ZCL command ID
 * @param direction  ZCL frame direction
 * @param payload    Raw ZCL payload bytes
 * @param len        Payload length in bytes
 */
typedef void (*zigbee_tunnel_cb_t)(uint16_t src_addr, uint8_t  src_ep,
                                   uint16_t dst_addr, uint8_t  dst_ep,
                                   uint16_t cluster_id, uint16_t profile_id,
                                   uint8_t  cmd_id,   uint8_t  direction,
                                   const uint8_t *payload, uint16_t len);

/** Initialise Zigbee as a router and start a join scan. */
void zigbee_init(void);

/** Trigger a new network join scan (call when not yet joined, e.g. button press). */
void zigbee_join_network(void);

/** Wipe stored Zigbee network data (zb_storage) – forces fresh join on next scan. */
void zigbee_factory_reset(void);

/** Register the callback that UDP comm will use to forward frames. */
void zigbee_set_tunnel_callback(zigbee_tunnel_cb_t cb);

/**
 * Thread-safe: enqueue a frame received from the peer ESP for injection
 * into the local Zigbee network.  Safe to call from any FreeRTOS task.
 */
void zigbee_inject_frame(uint16_t src_addr, uint8_t  src_ep,
                         uint16_t dst_addr, uint8_t  dst_ep,
                         uint16_t cluster_id, uint16_t profile_id,
                         uint8_t  cmd_id,   uint8_t  direction,
                         const uint8_t *payload, uint16_t len);

/**
 * Called when a raw Zigbee NWK frame is captured that should be forwarded
 * to the peer ESP.  Fired from the Zigbee task; callback must return fast.
 *
 * @param nwk_payload  Bytes starting at NWK Frame Control (FC byte)
 * @param nwk_len      Length of nwk_payload in bytes
 * @param nwk_dst      NWK destination address (for routing on peer)
 * @param nwk_src      NWK source address (for dedup)
 * @param nwk_seq      NWK sequence number (for dedup)
 */
typedef void (*zigbee_raw_tunnel_cb_t)(const uint8_t *nwk_payload, uint16_t nwk_len,
                                        uint16_t nwk_dst, uint16_t nwk_src,
                                        uint8_t nwk_seq);

/** Register the callback for raw NWK frame forwarding (called by udp_comm). */
void zigbee_set_raw_tunnel_callback(zigbee_raw_tunnel_cb_t cb);

/**
 * Thread-safe: enqueue a raw NWK frame received from the peer ESP for
 * retransmission on the local radio.  Safe to call from any FreeRTOS task.
 *
 * @param nwk_payload  Bytes starting at NWK Frame Control
 * @param nwk_len      Length in bytes
 * @param nwk_dst      NWK destination (determines MAC broadcast vs unicast)
 */
void zigbee_inject_raw_frame(const uint8_t *nwk_payload, uint16_t nwk_len,
                              uint16_t nwk_dst);

#ifdef __cplusplus
}
#endif
