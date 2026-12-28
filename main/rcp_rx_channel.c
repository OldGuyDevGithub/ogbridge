// Copyright (c) 2026 OldGuyDevelopment

/**
 * rcp_rx_channel.c  –  channel of the frames received by the external radio
 *
 * ESP-IDF 5.4 drops the channel on the way from the external radio to the
 * Zigbee stack: ReceiveDone() in esp_radio_spinel.cpp hands over a frame info
 * in which it was never set, so the stack gets whatever was in memory.  The
 * stack stores it with every beacon.  A board that has no network yet heard an
 * open network at -44 dBm "on channel 130" and never tried to join it
 * (2026-12-28).  Boards that already know their network are not affected.
 *
 * The radio receives on one channel at a time, the one the stack set last.
 * Called with the Zigbee lock held.  Link option --wrap, see CMakeLists.txt.
 */

#include "rcp_rx_channel.h"

static uint8_t s_channel;       /* 0 = not set yet */

ezb_err_t __real_ezb_plat_radio_receive(uint8_t channel);
ezb_err_t __wrap_ezb_plat_radio_receive(uint8_t channel);

ezb_err_t __wrap_ezb_plat_radio_receive(uint8_t channel)
{
    ezb_err_t err = __real_ezb_plat_radio_receive(channel);
    if (err == EZB_ERR_NONE) s_channel = channel;
    return err;
}

void rcp_set_rx_channel(ezb_radio_frame_t *frame)
{
    if (s_channel) frame->channel = s_channel;
}
