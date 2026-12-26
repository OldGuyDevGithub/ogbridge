// Copyright (c) 2026 OldGuyDevelopment

#pragma once

/**
 * ota  –  firmware update over WiFi
 *
 * The upload goes into the partition that is not running.  After the restart
 * the new firmware is on probation: it has to reach WiFi and start the Zigbee
 * stack, which includes finding the external radio.  If it does not manage that
 * within five minutes, or crashes before, the previous firmware comes back.
 */

#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start the check of a new firmware.  Call at the end of the boot. */
void ota_check_start(void);

/** POST /ota: body = ogbridge.bin, header "X-OGBridge: ota" */
esp_err_t ota_upload_handler(httpd_req_t *req);

/** GET /ota: version, partition and state of the running firmware */
esp_err_t ota_info_handler(httpd_req_t *req);

#ifdef __cplusplus
}
#endif
