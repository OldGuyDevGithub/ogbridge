#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Configure GPIO1 as an input with interrupt on both edges.
 *
 * Press behaviour:
 *   < 3 s  – opens the Zigbee network for device joins (180 s)
 *   >= 3 s – wipes the NVS configuration and reboots into AP setup mode
 */
void button_init(void);

#ifdef __cplusplus
}
#endif
