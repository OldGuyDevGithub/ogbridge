#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Create the UDP socket, start the receive task, and register the Zigbee
 * tunnel callback so that locally-received ZCL frames are forwarded to the
 * peer ESP automatically.
 *
 * Call after wifi_init() and zigbee_init().
 */
void udp_comm_init(void);

/**
 * Encode and transmit a ZCL frame to the peer ESP over UDP.
 * Thread-safe; can be called from any task.
 */
void udp_send_zigbee_frame(uint16_t src_addr, uint8_t  src_ep,
                           uint16_t dst_addr, uint8_t  dst_ep,
                           uint16_t cluster_id, uint16_t profile_id,
                           uint8_t  cmd_id,   uint8_t  direction,
                           const uint8_t *payload, uint16_t payload_len);

#ifdef __cplusplus
}
#endif
