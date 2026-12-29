// Copyright (c) 2026 OldGuyDevelopment

/**
 * radio_board.c  –  see radio_board.h, the frames are in radio_line.c
 *
 * The radio board has room for two firmwares.  It keeps the old one until the
 * new one is complete, checked and has worked for a minute, see
 * radio/components/bridge_radio.
 */

#include "radio_board.h"
#include "led_status.h"
#include "radio_line.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "RADIO";

#define ASK_TRIES           3
#define ASK_WAIT_US         (300LL * 1000)
#define ASK_PAUSE_MS        2000
#define MAX_UPDATES         2           /* per firmware, then somebody has to look */
#define RESTART_MS          1500
#define FALLBACK_US         (75LL * 1000 * 1000)    /* unasked, the radio board goes back after 60 s */

static const char *volatile s_problem;
static const char *volatile s_hint;
static char                 s_text[RADIO_TEXT_MAX];
static char                 s_progress[80];
static int64_t              s_updated_us;           /* 0: no update since the start */

/* ------------------------------------------------------------------ */
/*  Is it there?                                                        */
/* ------------------------------------------------------------------ */
static void line_open(const esp_zigbee_uart_config_t *u)
{
    ESP_ERROR_CHECK(uart_driver_install(u->port, 1024, 0, 0, NULL, ESP_INTR_FLAG_IRAM));
    ESP_ERROR_CHECK(uart_param_config(u->port, &u->uart_config));
    ESP_ERROR_CHECK(uart_set_pin(u->port, u->tx_pin, u->rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
}

static bool ask(const esp_zigbee_uart_config_t *u, char *text, size_t size)
{
    uint8_t        question[RADIO_QUESTION_MAX], answer[RADIO_ANSWER_MAX], buf[64];
    size_t         len = radio_question(question);
    radio_reader_t reader = { .buf = answer, .size = sizeof(answer) };
    bool           answered = false;

    line_open(u);
    for (int i = 0; i < ASK_TRIES && !answered; i++) {
        uart_write_bytes(u->port, question, len);
        int64_t end = esp_timer_get_time() + ASK_WAIT_US;
        while (!answered && esp_timer_get_time() < end) {
            int n = uart_read_bytes(u->port, buf, sizeof(buf), pdMS_TO_TICKS(20));
            for (int k = 0; k < n && !answered; k++) {
                size_t got = radio_frame_byte(&reader, buf[k]);
                answered = got && radio_answer(answer, got, text, size);
            }
        }
    }
    uart_driver_delete(u->port);
    return answered;
}

/* A radio board that runs holds its sending line high, also while it is silent.
 * So a weak pull to ground tells a dead line from a radio that is only deaf. */
static bool holds_line(int rx_pin)
{
    gpio_set_pull_mode(rx_pin, GPIO_PULLDOWN_ONLY);
    vTaskDelay(pdMS_TO_TICKS(20));
    int high = 0;
    for (int i = 0; i < 20; i++) {
        high += gpio_get_level(rx_pin);
        vTaskDelay(1);
    }
    gpio_set_pull_mode(rx_pin, GPIO_PULLUP_ONLY);
    return high > 10;
}

/* The stack ends in a crash without its radio.  Wait here instead: the web page
 * stays reachable and tells what is wrong, and a radio that comes back is used. */
static void wait_for_answer(const esp_zigbee_uart_config_t *u)
{
    char        text[RADIO_TEXT_MAX];
    const char *last = NULL;
    while (!ask(u, text, sizeof(text))) {
        const char *problem = s_updated_us && esp_timer_get_time() - s_updated_us < FALLBACK_US
            ? "radio board does not answer with its new firmware, the old one comes back within a minute"
            : holds_line(u->rx_pin)
            ? "radio board is on but does not answer, check the wire 11-4, then unplug the box and plug it in again"
            : "radio board gives no sign of life, check 5V, G, the wire 10-5 and its firmware";
        if (problem != last) ESP_LOGE(TAG, "No Zigbee: %s", problem);
        s_problem = last = problem;
        led_status_no_radio(true);
        vTaskDelay(pdMS_TO_TICKS(ASK_PAUSE_MS));
    }
    if (last) ESP_LOGW(TAG, "The radio board answers again");
    ESP_LOGI(TAG, "Radio board: %s", text);
    strlcpy(s_text, text, sizeof(s_text));
    led_status_no_radio(false);
}

/* ------------------------------------------------------------------ */
/*  The firmware for it, part of this one (main/CMakeLists.txt)         */
/* ------------------------------------------------------------------ */
typedef struct {
    const uint8_t *data;
    size_t         size;
    uint32_t       build;
    char           version[32];
} image_t;

#define IMAGE(chip) \
    extern const uint8_t chip##_start[] asm("_binary_radio_" #chip "_bin_start"); \
    extern const uint8_t chip##_end[]   asm("_binary_radio_" #chip "_bin_end");
#if RADIO_IMAGE_ESP32H2
IMAGE(esp32h2)
#endif
#if RADIO_IMAGE_ESP32C6
IMAGE(esp32c6)
#endif

static bool find_image(const char *chip, image_t *img)
{
    img->data = NULL;
#if RADIO_IMAGE_ESP32H2
    if (!strcmp(chip, "esp32h2")) { img->data = esp32h2_start; img->size = esp32h2_end - esp32h2_start; }
#endif
#if RADIO_IMAGE_ESP32C6
    if (!strcmp(chip, "esp32c6")) { img->data = esp32c6_start; img->size = esp32c6_end - esp32c6_start; }
#endif
    if (!img->data) return false;

    esp_app_desc_t desc;
    memcpy(&desc, img->data + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t), sizeof(desc));
    const uint8_t *sha = desc.app_elf_sha256;
    img->build = (uint32_t)sha[0] << 24 | sha[1] << 16 | sha[2] << 8 | sha[3];
    strlcpy(img->version, desc.version, sizeof(img->version));
    return desc.magic_word == ESP_APP_DESC_MAGIC_WORD;
}

/* ------------------------------------------------------------------ */
/*  How often was it tried?                                             */
/* ------------------------------------------------------------------ */
static uint8_t updates_tried(uint32_t build)
{
    nvs_handle_t h;
    uint32_t     of = 0;
    uint8_t      n  = 0;
    if (nvs_open("radio_board", NVS_READONLY, &h) != ESP_OK) return 0;
    nvs_get_u32(h, "build", &of);
    nvs_get_u8(h, "tries", &n);
    nvs_close(h);
    return of == build ? n : 0;
}

static void remember_tries(uint32_t build, uint8_t n)
{
    nvs_handle_t h;
    if (nvs_open("radio_board", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, "build", build);
    nvs_set_u8(h, "tries", n);
    nvs_commit(h);
    nvs_close(h);
}

void radio_board_try_again(void)
{
    remember_tries(0, 0);
}

/* ------------------------------------------------------------------ */
/*  Update                                                              */
/* ------------------------------------------------------------------ */
static void line_write(void *ctx, const uint8_t *data, size_t len)
{
    uart_write_bytes(*(uart_port_t *)ctx, data, len);
}

static int line_read(void *ctx, int wait_ms)
{
    uint8_t byte;
    return uart_read_bytes(*(uart_port_t *)ctx, &byte, 1, pdMS_TO_TICKS(wait_ms)) == 1 ? byte : -1;
}

static void show_progress(void *ctx, size_t done, size_t size)
{
    (void)ctx;
    snprintf(s_progress, sizeof(s_progress), "the radio board gets its new firmware, %u %%",
             (unsigned)(done * 100 / size));
}

/* true: something was done, ask it again */
static bool update(const esp_zigbee_uart_config_t *u)
{
    static const char *const by_cable = "The radio board has old firmware that cannot be updated over WiFi. "
                                        "Zigbee works. Install it once with the USB cable at the radio board.";
    char     chip[12], version[32];
    uint32_t build;
    image_t  img;

    s_hint = NULL;
    if (!radio_answer_build(s_text, chip, version, &build)) {
        ESP_LOGW(TAG, "%s", by_cable);
        s_hint = by_cable;
        return false;
    }
    if (!find_image(chip, &img)) {
        ESP_LOGW(TAG, "This firmware contains none for the radio board %s", chip);
        return false;
    }
    uint8_t tries = updates_tried(img.build);
    if (build == img.build) {
        if (tries) remember_tries(0, 0);
        return false;
    }
    if (tries >= MAX_UPDATES) {
        s_hint = "The update of the radio board failed, it keeps its old firmware. "
                 "Upload the file again, or install it with the USB cable at the radio board.";
        ESP_LOGE(TAG, "%s", s_hint);
        return false;
    }
    remember_tries(img.build, tries + 1);

    ESP_LOGI(TAG, "Updating the radio board from %s %08lx to %s %08lx, %u bytes", version,
             (unsigned long)build, img.version, (unsigned long)img.build, (unsigned)img.size);
    show_progress(NULL, 0, 1);
    s_problem = s_progress;

    uart_port_t        port = u->port;
    const radio_wire_t wire = { line_write, line_read, show_progress, &port };
    int64_t            t0   = esp_timer_get_time();
    line_open(u);
    radio_update_result_t res = radio_update_send(&wire, img.data, img.size);
    uart_driver_delete(port);

    static const char *const text[] = {
        [RADIO_UPDATE_SENT]       = "sent and checked",
        [RADIO_UPDATE_NO_REPLY]   = "no reply",
        [RADIO_UPDATE_REFUSED]    = "the radio board refused it",
        [RADIO_UPDATE_BROKEN_OFF] = "broken off",
    };
    ESP_LOGW(TAG, "Firmware for the radio board: %s after %d ms", text[res],
             (int)((esp_timer_get_time() - t0) / 1000));
    s_updated_us = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(RESTART_MS));      /* it starts again in any case */
    return true;
}

void radio_board_prepare(const esp_zigbee_uart_config_t *uart)
{
    do wait_for_answer(uart); while (update(uart));
    s_problem = NULL;
}

const char *radio_board_problem(void) { return s_problem; }
const char *radio_board_text(void)    { return s_text; }
const char *radio_board_hint(void)    { return s_hint; }
