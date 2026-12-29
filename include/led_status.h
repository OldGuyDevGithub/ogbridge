// Copyright (c) 2026 OldGuyDevelopment

#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LED_STATE_SETUP,           /**< Blue slow blink  – AP broadcasting, waiting for config   */
    LED_STATE_CONNECTING,      /**< Yellow fast blink – trying to join home WiFi              */
    LED_STATE_CONNECTED,       /**< Green solid       – WiFi + Zigbee up, tunnel ready        */
    LED_STATE_ZB_SCANNING,     /**< Cyan fast blink   – Zigbee steering scan in progress      */
    LED_STATE_ZB_DISCONNECTED, /**< Red slow blink    – not on Zigbee network, retrying       */
} led_state_t;

/** Initialise the WS2812B on GPIO8 and start the LED task. */
void led_status_init(void);

/** Switch to a new steady state pattern. Thread-safe. */
void led_status_set(led_state_t state);

/** Blink white while "Identify" runs, whatever the state is. Thread-safe. */
void led_status_identify(bool on);

/** Blink red fast while the radio board does not answer. Thread-safe. */
void led_status_no_radio(bool on);

/** Trigger a one-shot purple flash (Zigbee/UDP activity). Thread-safe. */
void led_status_flash(void);

#ifdef __cplusplus
}
#endif