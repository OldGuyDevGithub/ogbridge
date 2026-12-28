// Copyright (c) 2026 OldGuyDevelopment

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "wifi_setup.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WIFI_APP_MODE_SETUP  = 0,  /**< AP mode – broadcasting "ogbridge-XXXXXX" */
    WIFI_APP_MODE_NORMAL = 1,  /**< STA mode – connected to the home router   */
} wifi_app_mode_t;

/** Read NVS config, start AP or STA accordingly, register event handlers. */
void wifi_init(void);

/** Returns the current operating mode (AP setup vs. STA normal). */
wifi_app_mode_t wifi_get_app_mode(void);

/** Returns true once a DHCP address has been obtained in STA mode. */
bool wifi_sta_is_connected(void);

/** Signal of the access point in dBm, 0 when not connected. */
int8_t wifi_get_rssi(void);

/** Own address in the home network, first number in the lowest byte, 0 when not connected. */
uint32_t wifi_get_ip(void);

/** Searches for networks (about 3 s, blocks).  Not while a connection is being made. */
bool wifi_scan_networks(void);

/** Networks of the last search, strongest first. */
int wifi_get_networks(const wifi_net_t **list);

/** Why the setup AP was opened although a network is configured. */
wifi_fail_t wifi_get_failure(int8_t *dbm, uint8_t *reason);

#ifdef __cplusplus
}
#endif
