#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Create the UDP socket, start the RX/HELLO tasks and register the socket
 * as transport for the Zigbee virtual link (zb_vlink).
 *
 * Call after wifi_init() and zigbee_init(), in STA mode only.
 */
void udp_comm_init(void);

#ifdef __cplusplus
}
#endif
