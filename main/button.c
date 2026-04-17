/**
 * button.c
 *
 * GPIO1 button with dual-function press detection:
 *    5 s – 10 s  : opens the Zigbee network for device joins (180 s)
 *   >= 10 s       : wipes NVS config and reboots into AP setup mode
 *
 * Presses shorter than 5 s are ignored to prevent accidental triggers.
 * Both edges are monitored via interrupt.  The actual action runs in a
 * dedicated FreeRTOS task to keep the ISR as short as possible.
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
#include <stdint.h>

static const char *TAG = "BUTTON";

#define BUTTON_GPIO         1
#define JOIN_PRESS_US       5000000LL   /*  5 s → open Zigbee network */
#define RESET_PRESS_US     10000000LL   /* 10 s → factory reset       */

/* Bit flags sent to the button task */
#define EVT_JOIN_PRESS      0x01
#define EVT_RESET_PRESS     0x02

static TaskHandle_t       s_btn_task_handle = NULL;
static volatile int64_t   s_press_start_us  = 0;

/* ------------------------------------------------------------------ */
/*  ISR – fires on both edges                                           */
/* ------------------------------------------------------------------ */
static void IRAM_ATTR button_isr(void *arg)
{
    int level = gpio_get_level(BUTTON_GPIO);

    if (level == 0) {
        /* Falling edge → button pressed */
        s_press_start_us = esp_timer_get_time();
    } else {
        /* Rising edge → button released */
        if (s_press_start_us > 0) {
            int64_t duration = esp_timer_get_time() - s_press_start_us;
            s_press_start_us = 0;

            uint32_t evt = 0;
            if (duration >= RESET_PRESS_US)
                evt = EVT_RESET_PRESS;
            else if (duration >= JOIN_PRESS_US)
                evt = EVT_JOIN_PRESS;
            /* < 5 s: ignored */
            if (evt == 0) return;

            BaseType_t woken = pdFALSE;
            vTaskNotifyGiveFromISR(s_btn_task_handle, &woken);
            /* Store which event it was in the notification value */
            xTaskNotifyFromISR(s_btn_task_handle, evt,
                               eSetValueWithOverwrite, &woken);
            portYIELD_FROM_ISR(woken);
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Button handler task                                                 */
/* ------------------------------------------------------------------ */
static void button_task(void *pv)
{
    uint32_t evt;
    while (1) {
        if (xTaskNotifyWait(0, ULONG_MAX, &evt, portMAX_DELAY) == pdTRUE) {
            if (evt & EVT_JOIN_PRESS) {
                ESP_LOGI(TAG, "5 s press – opening Zigbee network for 3 min");
                zigbee_join_network();
            }
            if (evt & EVT_RESET_PRESS) {
                ESP_LOGW(TAG, "10 s press – resetting WiFi config + Zigbee network");
                /* Wipe WiFi credentials */
                nvs_handle_t nvs_h;
                if (nvs_open("zb_cfg", NVS_READWRITE, &nvs_h) == ESP_OK) {
                    nvs_erase_all(nvs_h);
                    nvs_commit(nvs_h);
                    nvs_close(nvs_h);
                }
                /* Wipe stored Zigbee network (zb_storage partition) */
                zigbee_factory_reset();
                vTaskDelay(pdMS_TO_TICKS(500));
                esp_restart();
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void button_init(void)
{
    /* Start handler task first so the handle is valid before the ISR fires */
    xTaskCreate(button_task, "btn_task", 2048, NULL, 3, &s_btn_task_handle);

    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BUTTON_GPIO),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_ANYEDGE,  /* both press and release */
    };
    gpio_config(&io);
    gpio_install_isr_service(0);
    gpio_isr_handler_add(BUTTON_GPIO, button_isr, NULL);

    ESP_LOGI(TAG, "Button on GPIO%d: 5s=join scan, 10s=factory reset",
             BUTTON_GPIO);
}
