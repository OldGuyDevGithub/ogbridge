#pragma once

/**
 * radio_diag  –  what the shared WiFi/Zigbee radio really receives
 *
 * WiFi and 802.15.4 share one radio, and normal 802.15.4 reception has the
 * lowest priority.  This module makes the loss measurable and the two
 * settings that influence it switchable at runtime:
 *
 *   - Per neighbour: received link status frames against the one per 15 s
 *     every Zigbee router sends (broadcast, never repeated, so a missing
 *     one is a frame we did not hear).
 *   - With debug logging on: every unicast and MAC command with its timing,
 *     including how long after a sleepy child's poll we answered.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RADIO_PRIO_DEFAULT = 0,    /* driver default: LOW for normal RX/TX */
    RADIO_PRIO_HIGH    = 1,
    RADIO_PRIO_MIDDLE  = 2,
    RADIO_PRIO_LOW     = 3,
} radio_prio_t;

void radio_diag_init(void);

/** Priority of normal 802.15.4 RX/TX against WiFi, from the next frame on. */
void radio_diag_set_prio(radio_prio_t prio);

/** Restart the per-neighbour statistics. */
void radio_diag_reset(void);

/** Plain-text report, always NUL-terminated. */
void radio_diag_report(char *buf, size_t size);

#ifdef __cplusplus
}
#endif
