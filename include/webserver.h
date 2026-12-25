// Copyright (c) 2026 OldGuyDevelopment

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start the HTTP configuration server.
 *
 * Routes:
 *   GET  /        – config page (WiFi SSID, password, peer IP)
 *   POST /save    – persist settings to NVS and restart
 *   POST /reset   – wipe NVS config and restart into AP/setup mode
 */
void start_webserver(void);

#ifdef __cplusplus
}
#endif
