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

#ifdef __cplusplus
}
#endif
