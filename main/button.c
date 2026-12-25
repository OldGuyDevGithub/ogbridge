// Copyright (c) 2026 OldGuyDevelopment

/**
 * button.c
 *
 * BOOT button on the board (GPIO9), or a button / jumper wire from GPIO1 to
 * GND, with two hold times:
 *    5 s – 10 s  : join the Zigbee network / open it for joining (180 s)
 *   10 s – 30 s  : wipes the configuration and reboots into AP setup mode
 *   >= 30 s       : ignored, so that a button jammed in a case wipes nothing
 *
 * The action runs on release.  From 5 s on the LED flashes purple once per
 * second to show that the button can be released.
 *
 * The pin is polled, and a press only ends after RELEASE_MS without contact.
 * Edge interrupts restarted the 5 s timer on every contact bounce, so a
 * hand-held wire practically never registered.
 */

#include "button.h"
#include "zigbee_driver.h"
#include "led_status.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdbool.h>
#include <stdint.h>

static const char *TAG = "BUTTON";

#define BUTTON_GPIO        1
#define BOOT_GPIO          9        /* strapping pin, free to use after boot */
#define POLL_MS            20
#define RELEASE_MS         300      /* shorter gaps count as contact bounce */
#define MIN_PRESS_MS       100      /* shorter contacts are noise */
#define JOIN_PRESS_MS      5000
#define RESET_PRESS_MS     10000
#define JAMMED_MS          30000

static void factory_reset(void)
{
    nvs_handle_t nvs_h;
    if (nvs_open("zb_cfg", NVS_READWRITE, &nvs_h) == ESP_OK) {
        nvs_erase_all(nvs_h);
        nvs_commit(nvs_h);
        nvs_close(nvs_h);
    }
    zigbee_factory_reset();
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

/* ------------------------------------------------------------------ */
/*  Button task                                                         */
/* ------------------------------------------------------------------ */
static bool pressed(void)
{
    return gpio_get_level(BUTTON_GPIO) == 0 || gpio_get_level(BOOT_GPIO) == 0;
}

static void button_task(void *pv)
{
    int64_t start = 0, last_low = 0;    /* ms; start == 0: not pressed */
    int     flashed_s = 0;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        int64_t now = esp_timer_get_time() / 1000;

        if (pressed()) {
            if (start == 0) {
                start     = now;
                flashed_s = 0;
            }
            last_low = now;
            int held_s = (int)((now - start) / 1000);
            if (now - start >= JOIN_PRESS_MS && now - start < JAMMED_MS &&
                held_s != flashed_s) {
                flashed_s = held_s;
                led_status_flash();
            }
            continue;
        }
        if (start == 0 || now - last_low < RELEASE_MS) continue;

        int held = (int)(last_low - start);
        start = 0;
        if (held >= JAMMED_MS) {
            ESP_LOGW(TAG, "Held %d ms – ignored, button jammed?", held);
        } else if (held >= RESET_PRESS_MS) {
            ESP_LOGW(TAG, "Held %d ms – resetting WiFi config + Zigbee network", held);
            factory_reset();
        } else if (held >= JOIN_PRESS_MS) {
            ESP_LOGI(TAG, "Held %d ms – join network / open it for joining", held);
            zigbee_join_network();
        } else if (held >= MIN_PRESS_MS) {
            ESP_LOGI(TAG, "Held %d ms – too short, hold 5 to 9 s to join", held);
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void button_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BUTTON_GPIO) | (1ULL << BOOT_GPIO),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    xTaskCreate(button_task, "btn_task", 8192, NULL, 3, NULL);    /* calls the Zigbee stack */

    ESP_LOGI(TAG, "Button on GPIO%d and GPIO%d (BOOT): 5s=join scan, 10s=factory reset",
             BUTTON_GPIO, BOOT_GPIO);
}
