// Copyright (c) 2026 OldGuyDevelopment

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Configure GPIO1 (button or wire to GND) and start the polling task.
 *
 * Press behaviour, on release:
 *   5 s – 10 s – joins the Zigbee network, or opens it for joining (180 s)
 *   >= 10 s    – wipes the configuration and reboots into AP setup mode
 */
void button_init(void);

#ifdef __cplusplus
}
#endif
