// Copyright (c) 2026 OldGuyDevelopment

/**
 * wifi.c
 *
 * Boot logic:
 *   No NVS config      → look for networks, then AP mode "ogbridge-XXXXXX"
 *                        (open, 192.168.4.1)
 *   NVS has config     → STA mode; tries 10 times, falls back to AP on failure,
 *                        restarts every 5 min to try again
 *   STA connected      → webserver stays running on the STA IP
 *
 * Key design points:
 *  - Only the netif for the active mode is created (AP OR STA, not both).
 *  - When falling back STA→AP the STA netif is destroyed first to avoid
 *    a duplicate-netif crash.
 *  - The setup page offers the networks found just before the setup AP opened.
 *    Searching again switches the station on for a moment, next to the AP.
 *  - WIFI_STORAGE_RAM prevents reading stale credentials from the WiFi
 *    driver's own NVS area.
 *  - WIFI_EVENT_AP_START is awaited before returning so the SSID is
 *    actually on air when wifi_init() returns.
 */

#include "wifi.h"
#include "wifi_setup.h"
#include "led_status.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include <stdlib.h>
#include <string.h>

static const char *TAG = "WiFi";

#define BIT_AP_UP       BIT0
#define BIT_STA_GOT_IP  BIT1
#define BIT_STA_FAIL    BIT2
#define MAX_RETRIES     10      /* then fall back to AP; weak links need several tries */
#define CONNECT_WAIT_MS 60000   /* overall limit for the first connection */
#define AP_RETRY_MS     300000  /* fallback AP: try the router again after this time */

static EventGroupHandle_t s_evg;
static int                s_retries   = 0;
static wifi_app_mode_t    s_app_mode  = WIFI_APP_MODE_SETUP;
static bool               s_connected = false;
static esp_netif_t       *s_sta_netif = NULL;  /* kept so we can destroy it */
static volatile bool      s_use_sta   = false; /* connect and stay connected; not while only searching */

/* What the setup page shows */
static wifi_net_t         s_nets[WIFI_NETS_MAX];
static int                s_net_count = 0;

/* How the first connection went */
static volatile bool      s_accepted  = false; /* the access point let us in */
static volatile bool      s_refused   = false; /* it turned us away at the password */
static volatile uint8_t   s_reason    = 0;     /* last disconnect reason */
static wifi_fail_t        s_fail      = WIFI_FAIL_NONE;
static int8_t             s_fail_dbm  = 0;

static bool is_password_reason(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:               /* WPA3 ends like this too */
    case WIFI_REASON_MIC_FAILURE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return true;
    default:
        return false;
    }
}

/* ------------------------------------------------------------------ */
/*  Event handler                                                       */
/* ------------------------------------------------------------------ */
static void wifi_event_handler(void *arg, esp_event_base_t base,
                                int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_AP_START:
            xEventGroupSetBits(s_evg, BIT_AP_UP);
            break;
        case WIFI_EVENT_AP_STACONNECTED: {
            wifi_event_ap_staconnected_t *e = data;
            ESP_LOGI(TAG, "Client connected – MAC " MACSTR, MAC2STR(e->mac));
            break;
        }
        case WIFI_EVENT_AP_STADISCONNECTED: {
            wifi_event_ap_stadisconnected_t *e = data;
            ESP_LOGI(TAG, "Client disconnected – MAC " MACSTR, MAC2STR(e->mac));
            break;
        }
        case WIFI_EVENT_STA_START:
            if (s_use_sta) esp_wifi_connect();
            break;
        case WIFI_EVENT_STA_CONNECTED:
            s_accepted = true;      /* sent after the password was checked */
            break;
        case WIFI_EVENT_STA_DISCONNECTED: {
            wifi_event_sta_disconnected_t *disc = data;
            s_connected = false;
            if (!s_use_sta) break;
            s_reason = disc->reason;
            if (is_password_reason(disc->reason)) s_refused = true;
            if (s_retries < MAX_RETRIES) {
                s_retries++;
                ESP_LOGW(TAG, "WiFi disconnected (reason %d) – retry %d/%d",
                         disc->reason, s_retries, MAX_RETRIES);
                esp_wifi_connect();
            } else if (xEventGroupGetBits(s_evg) & BIT_STA_GOT_IP) {
                /* Connection was established at some point – this is a mid-run
                 * dropout (interference, AP reboot, etc.).  Reset the counter
                 * and keep retrying indefinitely rather than giving up. */
                s_retries = 0;
                ESP_LOGW(TAG, "WiFi lost (reason %d) – restarting reconnect loop",
                         disc->reason);
                led_status_set(LED_STATE_CONNECTING);
                esp_wifi_connect();
            } else {
                /* Never got an IP during boot – signal failure so start_sta_mode()
                 * can fall back to AP setup mode. */
                xEventGroupSetBits(s_evg, BIT_STA_FAIL);
            }
            break;
        }
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        s_retries   = 0;
        s_connected = true;
        led_status_set(LED_STATE_CONNECTED);
        ESP_LOGI(TAG, "==============================================");
        ESP_LOGI(TAG, "  Connected!  IP : " IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "  Config UI  : http://" IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "==============================================");
        xEventGroupSetBits(s_evg, BIT_STA_GOT_IP);
    }
}

/* ------------------------------------------------------------------ */
/*  Search for networks                                                 */
/* ------------------------------------------------------------------ */
static wifi_lock_t lock_of(wifi_auth_mode_t mode)
{
    switch (mode) {
    case WIFI_AUTH_OPEN:
        return WIFI_LOCK_OPEN;
    case WIFI_AUTH_WPA2_PSK:
    case WIFI_AUTH_WPA_WPA2_PSK:
    case WIFI_AUTH_WPA3_PSK:
    case WIFI_AUTH_WPA2_WPA3_PSK:
    case WIFI_AUTH_WPA3_EXT_PSK:
    case WIFI_AUTH_WPA3_EXT_PSK_MIXED_MODE:
        return WIFI_LOCK_PASSWORD;
    default:
        return WIFI_LOCK_UNSUPPORTED;
    }
}

bool wifi_scan_networks(void)
{
    wifi_mode_t mode;
    if (esp_wifi_get_mode(&mode) != ESP_OK) return false;
    /* The setup AP alone cannot search. */
    if (mode == WIFI_MODE_AP && esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK) return false;

    /* Right after a disconnect the driver may still be busy */
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 5 && err != ESP_OK; i++) {
        if (i) vTaskDelay(pdMS_TO_TICKS(200));
        err = esp_wifi_scan_start(NULL, true);
    }

    uint16_t          n    = 0;
    wifi_ap_record_t *recs = NULL;
    if (err == ESP_OK) {
        esp_wifi_scan_get_ap_num(&n);
        if (n > 40) n = 40;                 /* strongest first */
        recs = malloc((n ? n : 1) * sizeof(*recs));
        err  = recs ? esp_wifi_scan_get_ap_records(&n, recs) : ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        s_net_count = 0;
        ESP_LOGI(TAG, "Search: %u access point(s)", n);
        for (int i = 0; i < n; i++) {
            const char *ssid = (const char *)recs[i].ssid;
            ESP_LOGI(TAG, "  ch %2u  %4d dBm  auth %d  '%s'",
                     recs[i].primary, recs[i].rssi, recs[i].authmode, ssid);
            wifi_list_add(s_nets, &s_net_count, ssid, recs[i].rssi, lock_of(recs[i].authmode));
        }
    } else {
        esp_wifi_clear_ap_list();
        ESP_LOGW(TAG, "Search failed: %s", esp_err_to_name(err));
    }
    free(recs);

    if (mode == WIFI_MODE_AP) esp_wifi_set_mode(WIFI_MODE_AP);
    return err == ESP_OK;
}

int wifi_get_networks(const wifi_net_t **list)
{
    *list = s_nets;
    return s_net_count;
}

wifi_fail_t wifi_get_failure(int8_t *dbm, uint8_t *reason)
{
    *dbm    = s_fail_dbm;
    *reason = s_reason;
    return s_fail;
}

/* ------------------------------------------------------------------ */
/*  AP mode                                                             */
/* ------------------------------------------------------------------ */
static void start_ap_mode(void)
{
    s_app_mode = WIFI_APP_MODE_SETUP;
    led_status_set(LED_STATE_SETUP);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    char ssid[32];
    snprintf(ssid, sizeof(ssid), "ogbridge-%02X%02X%02X",
             mac[3], mac[4], mac[5]);

    esp_netif_create_default_wifi_ap();

    wifi_config_t cfg = {
        .ap = {
            /* ch 1 (2.412 GHz) — 63 MHz away from Zigbee ch 25 (2.475 GHz)
             * and 68 MHz from ch 26 (2.480 GHz).  Best separation available
             * while keeping a standard non-overlapping WiFi channel. */
            .channel        = 1,
            .max_connection = 4,
            .authmode       = WIFI_AUTH_OPEN,
            .ssid_len       = 0,
        },
    };
    strlcpy((char *)cfg.ap.ssid, ssid, sizeof(cfg.ap.ssid));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    /* Disable 802.11ax (HE) on the AP — some clients fail auth/assoc against
     * an open HE AP on the ESP32-C6; b/g/n is universally compatible. */
    ESP_ERROR_CHECK(esp_wifi_set_protocol(WIFI_IF_AP,
        WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    xEventGroupWaitBits(s_evg, BIT_AP_UP, pdFALSE, pdFALSE,
                        pdMS_TO_TICKS(3000));

    ESP_LOGI(TAG, "================================================");
    ESP_LOGI(TAG, "  SETUP MODE");
    ESP_LOGI(TAG, "  WiFi AP  : %s  (open, no password)", ssid);
    ESP_LOGI(TAG, "  STA MAC  : " MACSTR,
             MAC2STR(((uint8_t[]){mac[0], mac[1], mac[2],
                                  mac[3], mac[4], mac[5]-1})));
    ESP_LOGI(TAG, "  Config   : http://192.168.4.1");
    ESP_LOGI(TAG, "================================================");
}

/* ------------------------------------------------------------------ */
/*  After a power cut the router may need longer to boot than we do.    */
/*  The setup AP must not be the end then: restart and try again,       */
/*  unless somebody is using it.                                        */
/* ------------------------------------------------------------------ */
static void ap_retry_task(void *pv)
{
    wifi_sta_list_t clients;
    do {
        vTaskDelay(pdMS_TO_TICKS(AP_RETRY_MS));
    } while (esp_wifi_ap_get_sta_list(&clients) == ESP_OK && clients.num > 0);
    ESP_LOGW(TAG, "Trying the router again");
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
}

/* ------------------------------------------------------------------ */
/*  STA mode                                                            */
/* ------------------------------------------------------------------ */
static void start_sta_mode(const char *ssid, const char *password)
{
    s_app_mode = WIFI_APP_MODE_NORMAL;
    led_status_set(LED_STATE_CONNECTING);

    /* Print the STA MAC so the user can find the device in their router */
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    ESP_LOGI(TAG, "STA MAC  : " MACSTR "  (look for this in your router)",
             MAC2STR(mac));
    ESP_LOGI(TAG, "Connecting to '%s' (max %d attempts)...", ssid, MAX_RETRIES);

    s_sta_netif = esp_netif_create_default_wifi_sta();

    wifi_config_t cfg = { 0 };
    /* Both may fill their field completely, without a 0 at the end */
    memcpy(cfg.sta.ssid,     ssid,     strnlen(ssid,     sizeof(cfg.sta.ssid)));
    memcpy(cfg.sta.password, password, strnlen(password, sizeof(cfg.sta.password)));
    cfg.sta.threshold.authmode =
        (strlen(password) > 0) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    /* A mesh has several access points with this SSID.  The default fast scan
     * takes the first one that answers, however weak; look at all channels
     * and take the strongest. */
    cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    /* Disable PMF entirely.  capable=true causes SA-Query procedures when
     * a deauth frame is received; if the AP ignores SA-Query (common on
     * WPA2-only APs or buggy WPA3 mixed-mode implementations) the driver
     * disconnects with reason 209 and enters an unrecoverable reconnect
     * loop.  WPA2-PSK without PMF is stable and sufficient here. */
    cfg.sta.pmf_cfg.capable  = false;
    cfg.sta.pmf_cfg.required = false;

    s_use_sta = true;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    /* No power save: frames for the peer must not wait for a beacon. */
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    /* Do not give up the access point for a short gap in its beacons
     * (default 6 s): connecting again takes longer. */
    esp_wifi_set_inactive_time(WIFI_IF_STA, 30);
    /* The boards sit where they are needed for Zigbee, often at the edge of
     * WiFi coverage: at 13 dBm the access point lost us for minutes while we
     * still heard its beacons.  Unit is 0.25 dBm, so this is 19.5 dBm. */
    esp_wifi_set_max_tx_power(78);

    EventBits_t bits = xEventGroupWaitBits(s_evg,
                                           BIT_STA_GOT_IP | BIT_STA_FAIL,
                                           pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(CONNECT_WAIT_MS));
    if (bits & BIT_STA_GOT_IP) {
        led_status_set(LED_STATE_CONNECTED);
    } else {
        s_use_sta = false;
        wifi_ap_record_t ap;
        int8_t dbm = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
        esp_wifi_disconnect();              /* a running attempt would block the search */

        /* The strongest access point of this network counts, also in a mesh */
        const wifi_net_t *net = wifi_scan_networks()
                                ? wifi_list_find(s_nets, s_net_count, ssid) : NULL;
        if (net && (dbm == 0 || net->dbm > dbm)) dbm = net->dbm;
        s_fail     = wifi_fail_reason(s_accepted, s_refused, dbm);
        s_fail_dbm = dbm;
        ESP_LOGE(TAG, "Could not connect to '%s': %s (%d dBm, last reason %d, %d retries)",
                 ssid, wifi_fail_name(s_fail), dbm, s_reason, s_retries);
        ESP_LOGW(TAG, "Opening the setup AP, next try in %d min", AP_RETRY_MS / 60000);
        esp_wifi_stop();

        /* Destroy the STA netif before creating the AP netif.  This also takes it
         * out of the default handlers: they would use it when the station starts
         * again for a search. */
        if (s_sta_netif) {
            esp_netif_destroy_default_wifi(s_sta_netif);
            s_sta_netif = NULL;
        }

        start_ap_mode();
        xTaskCreate(ap_retry_task, "ap_retry", 3072, NULL, 1, NULL);
    }
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void wifi_init(void)
{
    s_evg = xEventGroupCreate();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL, NULL));

    nvs_handle_t h;
    char ssid[33]     = { 0 };
    char password[65] = { 0 };
    bool have_config  = false;

    if (nvs_open("zb_cfg", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(ssid);
        if (nvs_get_str(h, "wifi_ssid", ssid, &len) == ESP_OK && len > 1) {
            len = sizeof(password);
            nvs_get_str(h, "wifi_pass", password, &len);
            have_config = true;
        }
        nvs_close(h);
    }

    if (have_config) {
        start_sta_mode(ssid, password);
    } else {
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_start());
        wifi_scan_networks();
        esp_wifi_stop();
        start_ap_mode();
    }
}

wifi_app_mode_t wifi_get_app_mode(void)    { return s_app_mode;  }
bool            wifi_sta_is_connected(void) { return s_connected; }

uint32_t wifi_get_ip(void)
{
    esp_netif_ip_info_t info;
    esp_netif_t        *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    return s_connected && sta && esp_netif_get_ip_info(sta, &info) == ESP_OK ? info.ip.addr : 0;
}

int8_t wifi_get_rssi(void)
{
    int rssi = 0;
    return s_connected && esp_wifi_sta_get_rssi(&rssi) == ESP_OK ? (int8_t)rssi : 0;
}
