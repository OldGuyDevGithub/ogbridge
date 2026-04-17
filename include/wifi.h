#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WIFI_APP_MODE_SETUP  = 0,  /**< AP mode – broadcasting "zigbridge-XXXXXX" */
    WIFI_APP_MODE_NORMAL = 1,  /**< STA mode – connected to the home router   */
} wifi_app_mode_t;

/** Read NVS config, start AP or STA accordingly, register event handlers. */
void wifi_init(void);

/** Returns the current operating mode (AP setup vs. STA normal). */
wifi_app_mode_t wifi_get_app_mode(void);

/** Returns true once a DHCP address has been obtained in STA mode. */
bool wifi_sta_is_connected(void);

#ifdef __cplusplus
}
#endif
