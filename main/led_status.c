// Copyright (c) 2026 OldGuyDevelopment

/**
 * led_status.c
 *
 * Visual feedback via the WS2812B RGB LED on GPIO8 (ESP32-C6 DevKit).
 *
 *  Blue  slow blink  (1 Hz)  – AP setup mode
 *  Yellow fast blink  (4 Hz)  – connecting to WiFi
 *  Green solid               – connected, tunnel active
 *  Purple 80 ms flash         – Zigbee / UDP frame forwarded
 *  White fast blink           – "Identify" pressed in Home Assistant
 *  Red fast blink (4 Hz)      – the radio board does not answer
 */

#include "led_status.h"
#include "led_strip.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>

static const char *TAG = "LED";

#define LED_GPIO          8
#define LED_RMT_RES_HZ    (10 * 1000 * 1000)   /* 10 MHz RMT resolution */

/* Brightness values – tune DIM for comfortable indoor viewing */
#define FULL 80
#define DIM  50

static led_strip_handle_t  s_led   = NULL;
static volatile led_state_t s_state = LED_STATE_SETUP;
static volatile bool        s_flash = false;
static volatile bool        s_identify = false;
static volatile bool        s_no_radio = false;

/* ------------------------------------------------------------------ */
/*  Helpers                                                             */
/* ------------------------------------------------------------------ */
static void set_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_led) return;
    led_strip_set_pixel(s_led, 0, r, g, b);
    led_strip_refresh(s_led);
}

static void led_off(void)
{
    if (!s_led) return;
    led_strip_clear(s_led);
}

/* ------------------------------------------------------------------ */
/*  LED task                                                            */
/* ------------------------------------------------------------------ */
static void led_task(void *pv)
{
    bool toggle = false;

    while (1) {
        /* Which box is it?  Goes before everything else */
        if (s_identify) {
            toggle ? set_rgb(FULL, FULL, FULL) : led_off();
            toggle = !toggle;
            vTaskDelay(pdMS_TO_TICKS(125));
            continue;
        }

        /* Not a state: the WiFi sets those, and may come and go meanwhile */
        if (s_no_radio) {
            toggle ? set_rgb(DIM, 0, 0) : led_off();
            toggle = !toggle;
            vTaskDelay(pdMS_TO_TICKS(125));
            continue;
        }

        /* One-shot activity flash – purple */
        if (s_flash) {
            s_flash = false;
            set_rgb(DIM, 0, DIM);
            vTaskDelay(pdMS_TO_TICKS(80));
            /* restore will happen on next loop iteration */
            continue;
        }

        switch (s_state) {

        case LED_STATE_SETUP:
            /* Blue, 1 Hz blink */
            toggle ? set_rgb(0, 0, DIM) : led_off();
            toggle = !toggle;
            vTaskDelay(pdMS_TO_TICKS(500));
            break;

        case LED_STATE_CONNECTING:
            /* Yellow (R+G), 4 Hz blink */
            toggle ? set_rgb(DIM, DIM / 2, 0) : led_off();
            toggle = !toggle;
            vTaskDelay(pdMS_TO_TICKS(125));
            break;

        case LED_STATE_CONNECTED:
            /* Solid green */
            set_rgb(0, DIM, 0);
            vTaskDelay(pdMS_TO_TICKS(200));
            break;

        case LED_STATE_ZB_SCANNING:
            /* Cyan (G+B), 4 Hz – actively scanning for Zigbee network */
            toggle ? set_rgb(0, DIM, DIM) : led_off();
            toggle = !toggle;
            vTaskDelay(pdMS_TO_TICKS(125));
            break;

        case LED_STATE_ZB_DISCONNECTED:
            /* Red, 1 Hz – not on Zigbee network, waiting to retry */
            toggle ? set_rgb(DIM, 0, 0) : led_off();
            toggle = !toggle;
            vTaskDelay(pdMS_TO_TICKS(500));
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void led_status_init(void)
{
    led_strip_config_t strip_cfg = {
        .strip_gpio_num         = LED_GPIO,
        .max_leds               = 1,
        .led_model              = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags.invert_out       = false,
    };
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src        = RMT_CLK_SRC_DEFAULT,
        .resolution_hz  = LED_RMT_RES_HZ,
        .flags.with_dma = false,
    };

    esp_err_t err = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_led);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "led_strip init failed: %s", esp_err_to_name(err));
        return;
    }
    /* Brief white flash at full brightness – confirms LED hardware is alive */
    led_strip_set_pixel(s_led, 0, FULL, FULL, FULL);
    led_strip_refresh(s_led);
    vTaskDelay(pdMS_TO_TICKS(300));
    led_strip_clear(s_led);
    led_strip_refresh(s_led);
    vTaskDelay(pdMS_TO_TICKS(100));

    xTaskCreate(led_task, "led_task", 2048, NULL, 2, NULL);
    ESP_LOGI(TAG, "LED status initialised (GPIO%d)", LED_GPIO);
}

void led_status_set(led_state_t state)
{
    s_state = state;
}

void led_status_identify(bool on)
{
    s_identify = on;
}

void led_status_no_radio(bool on)
{
    s_no_radio = on;
}

void led_status_flash(void)
{
    s_flash = true;
}