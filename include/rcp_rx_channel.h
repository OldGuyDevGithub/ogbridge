// Copyright (c) 2026 OldGuyDevelopment

#pragma once

#include "ezbee/platform/radio.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Enters the channel into a frame received by the external radio, see rcp_rx_channel.c. */
void rcp_set_rx_channel(ezb_radio_frame_t *frame);

#ifdef __cplusplus
}
#endif
