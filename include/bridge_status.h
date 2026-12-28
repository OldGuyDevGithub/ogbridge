// Copyright (c) 2026 OldGuyDevelopment

#pragma once

/**
 * bridge_status  –  what the bridge reports about itself over Zigbee
 *
 * Standard Binary Input and Analog Input clusters with a description, which
 * Zigbee2MQTT and ZHA turn into entities without a converter.  Changes of the
 * tunnel state are reported at once, all values every 5 minutes.
 *
 * When the tunnel is down only the bridge on the coordinator's side can still
 * report it; the remote one is cut off.
 */

#include "mac_frame.h"
#include "ezbee/af.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Add the clusters to endpoint 1 and the endpoints 2 to 6 to the device,
 *  before it is registered. */
void bridge_status_add_clusters(ezb_af_device_desc_t dev, ezb_af_ep_desc_t ep1);

/** Start watching and reporting.  Call after zigbee_init(). */
void bridge_status_start(void);

/** A frame came in from the radio or the tunnel (PSDU without FCS). */
void bridge_status_frame_in(const mac_hdr_t *h, const uint8_t *psdu, uint8_t len);

/** The next hop, or the peer at the far end of the tunnel, confirmed a frame. */
void bridge_status_frame_delivered(const mac_hdr_t *h, const uint8_t *psdu, uint8_t len);

/** Messages of devices to the coordinator that this bridge took but could not
 *  pass on. */
uint32_t bridge_status_missed(void);

#ifdef __cplusplus
}
#endif
