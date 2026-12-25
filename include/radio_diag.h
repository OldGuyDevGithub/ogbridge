// Copyright (c) 2026 OldGuyDevelopment

#pragma once

/**
 * radio_diag  –  what the Zigbee radio really receives and sends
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

void radio_diag_init(void);

/** Restart the per-neighbour statistics. */
void radio_diag_reset(void);

/** Plain-text report, always NUL-terminated. */
void radio_diag_report(char *buf, size_t size);

#ifdef __cplusplus
}
#endif
