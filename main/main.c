/**
 * main.c  –  zigbridge  (ESP32-C6 Zigbee-WLAN Gateway)
 */

#include <stdio.h>
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "wifi.h"
#include "zigbee_driver.h"
#include "udp_comm.h"
#include "webserver.h"
#include "button.h"
#include "led_status.h"
#include "log_sink.h"

static const char *TAG = "MAIN";

void app_main(void)
{
    /* Install log ring-buffer sink first so every subsequent log line is
     * captured and streamable via the /logs HTTP endpoint. */
    log_sink_init();

    /* ── Print a very visible banner immediately on boot ── */
    printf("\n\n");
    printf("=========================================\n");
    printf("  zigbridge  –  ESP32-C6 Zigbee Gateway  \n");
    printf("=========================================\n\n");

    /* Chip info (confirms firmware actually runs) */
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);
    ESP_LOGI(TAG, "Chip: ESP32-C6  cores=%d  flash=%luMB",
             chip.cores, (unsigned long)(flash_size / (1024 * 1024)));

    /* ── Step 1: LED (no dependencies, gives visual heartbeat) ── */
    ESP_LOGI(TAG, "[1/6] LED init...");
    led_status_init();
    ESP_LOGI(TAG, "[1/6] LED OK – should be blinking blue");

    /* ── Step 2: NVS ── */
    ESP_LOGI(TAG, "[2/6] NVS init...");
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* Partition layout changed – erase and reinitialise */
        ESP_LOGW(TAG, "NVS partition corrupt or version mismatch – erasing");
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    ESP_LOGI(TAG, "[2/6] NVS OK");

    /* ── Step 3: Network / event infrastructure ── */
    ESP_LOGI(TAG, "[3/6] netif + event loop init...");
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_LOGI(TAG, "[3/6] netif OK");

    /* ── Step 4: WiFi ── */
    ESP_LOGI(TAG, "[4/6] WiFi init...");
    wifi_init();
    ESP_LOGI(TAG, "[4/6] WiFi OK (mode=%s)",
             wifi_get_app_mode() == WIFI_APP_MODE_SETUP ? "AP-SETUP" : "STA");

    /* ── Step 5: Zigbee ── */
    ESP_LOGI(TAG, "[5/6] Zigbee init...");
    zigbee_init();
    ESP_LOGI(TAG, "[5/6] Zigbee task started (press button 5 s to join network)");

    /* ── Step 6: Services ── */
    ESP_LOGI(TAG, "[6/6] Starting webserver, UDP tunnel, button...");
    start_webserver();
    if (wifi_get_app_mode() == WIFI_APP_MODE_NORMAL) {
        udp_comm_init();
    }
    button_init();
    ESP_LOGI(TAG, "[6/6] All services up");

    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "Boot complete.");
    if (wifi_get_app_mode() == WIFI_APP_MODE_SETUP) {
        ESP_LOGI(TAG, "  SETUP MODE: connect to 'zigbridge-XXXXXX' WiFi");
        ESP_LOGI(TAG, "  then open http://192.168.4.1 to configure");
    } else {
        ESP_LOGI(TAG, "  LED green solid  = WiFi connected");
        ESP_LOGI(TAG, "  LED purple flash = Zigbee frame forwarded");
    }
    ESP_LOGI(TAG, "  Button 5 s  = join Zigbee network");
    ESP_LOGI(TAG, "  Button 10 s = factory reset");
}