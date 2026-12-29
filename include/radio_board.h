// Copyright (c) 2026 OldGuyDevelopment

#pragma once

#include "esp_zigbee.h"

/**
 * radio_board  –  the second chip, before the Zigbee stack uses it
 *
 * Waits until the radio board answers, and brings it to the firmware that is
 * part of this one.  So one upload updates both boards.
 */

/** Returns when the radio board answers and is up to date, or cannot be updated. */
void radio_board_prepare(const esp_zigbee_uart_config_t *uart);

/** NULL while there is Zigbee, else what to check or what is going on, one sentence. */
const char *radio_board_problem(void);

/** What the radio board answered: chip, version, time and reason of its last start. */
const char *radio_board_text(void);

/** NULL, or why its firmware could not be updated. */
const char *radio_board_hint(void);

/** Forget failed updates, the user has uploaded a file again. */
void radio_board_try_again(void);
