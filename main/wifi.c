/**
 * wifi.c
 *
 * Boot logic:
 *   No NVS config      → AP mode "zigbridge-XXXXXX" (open, 192.168.4.1)
 *   NVS has config     → STA mode; tries 3 times, falls back to AP on failure
 *   STA connected      → webserver stays running on the STA IP
 *
 * Key design points:
 *  - Only the netif for the active mode is created (AP OR STA, not both).
 *  - When falling back STA→AP the STA netif is destroyed first to avoid
 *    a duplicate-netif crash.
 *  - WIFI_STORAGE_RAM prevents reading stale credentials from the WiFi
 *    driver's own NVS area.
 *  - WIFI_EVENT_AP_START is awaited before returning so the SSID is
 *    actually on air when wifi_init() returns.
 */

#include "wifi.h"
#include "led_status.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include <string.h>

static const char *TAG = "WiFi";

#define BIT_AP_UP       BIT0
#define BIT_STA_GOT_IP  BIT1
#define BIT_STA_FAIL    BIT2
#define MAX_RETRIES     3       /* fall back to AP after 3 failed attempts */

static EventGroupHandle_t s_evg;
static int                s_retries   = 0;
static wifi_app_mode_t    s_app_mode  = WIFI_APP_MODE_SETUP;
static bool               s_connected = false;
static esp_netif_t       *s_sta_netif = NULL;  /* kept so we can destroy it */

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
            esp_wifi_connect();
            break;
        case WIFI_EVENT_STA_DISCONNECTED:
            s_connected = false;
            if (s_retries < MAX_RETRIES) {
                s_retries++;
                ESP_LOGW(TAG, "Connect attempt %d/%d failed – retrying...",
                         s_retries, MAX_RETRIES);
                esp_wifi_connect();
            } else {
                xEventGroupSetBits(s_evg, BIT_STA_FAIL);
            }
            break;
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        s_retries   = 0;
        s_connected = true;
        ESP_LOGI(TAG, "==============================================");
        ESP_LOGI(TAG, "  Connected!  IP : " IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "  Config UI  : http://" IPSTR, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "==============================================");
        xEventGroupSetBits(s_evg, BIT_STA_GOT_IP);
    }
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
    snprintf(ssid, sizeof(ssid), "zigbridge-%02X%02X%02X",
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
    strlcpy((char *)cfg.sta.ssid,     ssid,     sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, password, sizeof(cfg.sta.password));
    cfg.sta.threshold.authmode =
        (strlen(password) > 0) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    EventBits_t bits = xEventGroupWaitBits(s_evg,
                                           BIT_STA_GOT_IP | BIT_STA_FAIL,
                                           pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(30000));
    if (bits & BIT_STA_GOT_IP) {
        led_status_set(LED_STATE_CONNECTED);
    } else {
        ESP_LOGE(TAG, "Could not connect to '%s' after %d attempts",
                 ssid, MAX_RETRIES);
        ESP_LOGW(TAG, "Credentials ignored – opening setup AP");
        esp_wifi_stop();

        /* Destroy the STA netif before creating the AP netif */
        if (s_sta_netif) {
            esp_netif_destroy(s_sta_netif);
            s_sta_netif = NULL;
        }

        start_ap_mode();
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
        start_ap_mode();
    }
}

wifi_app_mode_t wifi_get_app_mode(void)    { return s_app_mode;  }
bool            wifi_sta_is_connected(void) { return s_connected; }