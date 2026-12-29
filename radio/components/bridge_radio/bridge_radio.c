// Copyright (c) 2026 OldGuyDevelopment

/**
 * bridge_radio.c  –  what we add to Espressif's ot_rcp
 *
 * The radio board has no cable and no web page, only the UART to the main C6.
 *  - Asked for its version it also tells why it started last, how long it has
 *    been running and where it crashed.  The main C6 writes that to its log.
 *  - It starts anew when it is cut off from the main C6 for some minutes.  There
 *    is no reset wire, so nobody else could help.
 *  - The main C6 can send it a new firmware.  It goes back to the previous one
 *    by itself if the new one does not work.
 *
 * Hooked in with the link option --wrap, ot_rcp itself is unchanged.
 */

#include "radio_line.h"
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_ota_ops.h"
#include "esp_private/panic_internal.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "openthread/error.h"
#include "openthread/instance.h"
#include "openthread/platform/radio.h"
#include "riscv/rvruntime-frames.h"
#include "sdkconfig.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* In a Zigbee network the main C6 has something to send every 15 s at the latest,
 * and every request gets an answer.  Before it has joined it may be silent for
 * days, and a restart of the radio would crash it. */
#define SILENCE_US      (180LL * 1000 * 1000)
#define CHECK_US        (10LL * 1000 * 1000)

#define UPDATE_SILENCE_MS   6000        /* the main C6 has given up */
#define UPDATE_STACK        5120
#define HOST_UART           UART_NUM_0  /* fixed in ot_rcp */

/* A new firmware has to be asked for its version soon, and the Zigbee stack has
 * to run with it for a minute.  That stack asks once more when it starts. */
#define TRIAL_ASKED_US      (60LL * 1000 * 1000)
#define TRIAL_WORKS_US      (60LL * 1000 * 1000)
#define TRIAL_END_US        (300LL * 1000 * 1000)

#define TEXT_MAX        128         /* the main C6 reads no more, with the final 0 */

/* RTC memory survives the restart */
#define NOTE_MAGIC      0x4F475231u
static RTC_NOINIT_ATTR struct {
    uint32_t magic;
    uint32_t pc, ra;                /* after a crash, else 0 */
    char     text[40];              /* what happened, or the task that crashed */
} s_note;

static char             s_last[40]; /* note of the last run */
static volatile int64_t s_heard_us, s_sent_us, s_asked_us;
static volatile int     s_questions;
static volatile bool    s_in_network;
static bool             s_trial;            /* new firmware, not confirmed yet */

static void note(const char *text, uint32_t pc, uint32_t ra)
{
    strlcpy(s_note.text, text, sizeof(s_note.text));
    s_note.pc    = pc;
    s_note.ra    = ra;
    s_note.magic = NOTE_MAGIC;
}

/* ------------------------------------------------------------------ */
/*  Version, asked by the main C6 before it starts its Zigbee stack     */
/* ------------------------------------------------------------------ */
const char *__wrap_otGetVersionString(void);
const char *__wrap_otGetVersionString(void)
{
    static const char *const reason[] = {
        [ESP_RST_UNKNOWN]  = "unknown",     [ESP_RST_POWERON]  = "power on",
        [ESP_RST_EXT]      = "reset pin",   [ESP_RST_SW]       = "restarted itself",
        [ESP_RST_PANIC]    = "crash",       [ESP_RST_INT_WDT]  = "hung (interrupt)",
        [ESP_RST_TASK_WDT] = "hung (task)", [ESP_RST_WDT]      = "hung",
        [ESP_RST_BROWNOUT] = "supply voltage too low",
        [ESP_RST_USB]      = "USB",
    };
    static char    text[TEXT_MAX];
    unsigned       why = (unsigned)esp_reset_reason();
    const uint8_t *sha = esp_app_get_description()->app_elf_sha256;
    s_asked_us  = esp_timer_get_time();
    s_questions = s_questions + 1;
    snprintf(text, sizeof(text), "%s %s %02x%02x%02x%02x, up %" PRIu32 " s, last start: %s%s%s",
             CONFIG_IDF_TARGET, esp_app_get_description()->version, sha[0], sha[1], sha[2], sha[3],
             (uint32_t)(esp_timer_get_time() / 1000000),
             why < sizeof(reason) / sizeof(reason[0]) && reason[why] ? reason[why] : "other",
             s_last[0] ? ", " : "", s_last);
    return text;
}

/* ------------------------------------------------------------------ */
/*  New firmware from the main C6 (frames: main/radio_line.c)           */
/* ------------------------------------------------------------------ */
static esp_ota_handle_t       s_ota;
static const esp_partition_t *s_part;
static TaskHandle_t           s_update_task;        /* set: the radio has stopped */
static uint8_t                s_line[RADIO_UPDATE_FRAME_MAX], s_frame[RADIO_UPDATE_FRAME_MAX];
static radio_reader_t         s_reader = { .buf = s_line, .size = sizeof(s_line), .only = RADIO_UPDATE_HEAD };
static volatile size_t        s_frame_len;          /* 0: s_frame is free */

static bool flash_begin(size_t size)
{
    if (s_trial) {
        /* The main C6 went back to its previous firmware before this one was
         * confirmed.  The one before it is still here. */
        note("taken back by the main C6", 0, 0);
        esp_ota_mark_app_invalid_rollback_and_reboot();
        return false;
    }
    s_part = esp_ota_get_next_update_partition(NULL);
    return s_part && size > 0 && size <= s_part->size &&
           esp_ota_begin(s_part, OTA_WITH_SEQUENTIAL_WRITES, &s_ota) == ESP_OK;
}

static bool flash_write(const uint8_t *data, size_t len)
{
    return esp_ota_write(s_ota, data, len) == ESP_OK;
}

/* Checks the checksums and that it is made for this chip */
static bool flash_finish(void)
{
    return esp_ota_end(s_ota) == ESP_OK && esp_ota_set_boot_partition(s_part) == ESP_OK;
}

static void update_task(void *arg)
{
    (void)arg;
    static const radio_flash_t flash = { flash_begin, flash_write, flash_finish };
    radio_receiver_t           rx    = { .flash = &flash };
    uint8_t                    reply[RADIO_UPDATE_REPLY_MAX];

    while (!rx.failed && ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(rx.done ? 500 : UPDATE_SILENCE_MS))) {
        size_t len  = radio_update_take(&rx, s_frame, s_frame_len, reply);
        s_frame_len = 0;
        if (len) uart_write_bytes(HOST_UART, reply, len);
    }
    note(rx.done ? "update" : rx.failed ? "update failed" : "update broken off", 0, 0);
    uart_wait_tx_done(HOST_UART, pdMS_TO_TICKS(100));
    esp_restart();                  /* also after a failure: the radio has stopped */
}

/* true: these bytes belong to an update, not to the radio */
static bool take_update(const uint8_t *buf, uint16_t len)
{
    for (uint16_t i = 0; i < len; i++) {
        size_t n = radio_frame_byte(&s_reader, buf[i]);
        if (!n || s_frame_len) continue;            /* not complete, or a repeated one */
        if (!s_update_task &&
            (!radio_update_wanted(s_line, n) ||
             xTaskCreate(update_task, "update", UPDATE_STACK, NULL, 4, &s_update_task) != pdPASS)) continue;
        memcpy(s_frame, s_line, n);
        s_frame_len = n;
        xTaskNotifyGive(s_update_task);
    }
    return s_update_task != NULL;
}

/* A new firmware on trial.  A crash or a restart in this time makes the
 * bootloader take the previous one again. */
static void trial_task(void *arg)
{
    (void)arg;
    int64_t now;
    do {
        vTaskDelay(pdMS_TO_TICKS(1000));
        now = esp_timer_get_time();
        if (s_questions >= 2 && now - s_asked_us > TRIAL_WORKS_US) {
            esp_ota_mark_app_valid_cancel_rollback();
            s_trial = false;
            vTaskDelete(NULL);
        }
    } while (now < (s_questions ? TRIAL_END_US : TRIAL_ASKED_US));
    note("new firmware did not work", 0, 0);
    esp_ota_mark_app_invalid_rollback_and_reboot();
    s_trial = false;                /* only without a previous firmware */
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------------ */
/*  Cut off from the main C6?                                           */
/* ------------------------------------------------------------------ */
void __real_otNcpHdlcReceive(const uint8_t *buf, uint16_t len);
void __wrap_otNcpHdlcReceive(const uint8_t *buf, uint16_t len);
void __wrap_otNcpHdlcReceive(const uint8_t *buf, uint16_t len)
{
    s_heard_us = esp_timer_get_time();
    if (!take_update(buf, len)) __real_otNcpHdlcReceive(buf, len);
}

otError __real_otPlatUartSend(const uint8_t *buf, uint16_t len);
otError __wrap_otPlatUartSend(const uint8_t *buf, uint16_t len);
otError __wrap_otPlatUartSend(const uint8_t *buf, uint16_t len)
{
    if (s_update_task) return OT_ERROR_NONE;        /* never "done": nothing more comes */
    otError err = __real_otPlatUartSend(buf, len);
    if (err == OT_ERROR_NONE) s_sent_us = esp_timer_get_time();
    return err;
}

void __real_otPlatRadioSetPanId(otInstance *instance, otPanId pan);
void __wrap_otPlatRadioSetPanId(otInstance *instance, otPanId pan);
void __wrap_otPlatRadioSetPanId(otInstance *instance, otPanId pan)
{
    s_in_network = pan != 0xFFFF && pan != 0;
    __real_otPlatRadioSetPanId(instance, pan);
}

static void check_cb(void *arg)
{
    (void)arg;
    static int mute_checks;         /* two in a row: the answer may be on its way just now */
    bool deaf   = s_in_network && esp_timer_get_time() - s_heard_us > SILENCE_US;
    mute_checks = s_heard_us - s_sent_us > SILENCE_US ? mute_checks + 1 : 0;
    if (s_update_task || (!deaf && mute_checks < 2)) return;
    note(deaf ? "heard nothing from the main C6" : "could not send to the main C6", 0, 0);
    esp_restart();
}

void __real_otAppNcpInit(otInstance *instance);
void __wrap_otAppNcpInit(otInstance *instance);
void __wrap_otAppNcpInit(otInstance *instance)
{
    if (s_note.magic == NOTE_MAGIC && esp_reset_reason() != ESP_RST_POWERON) {
        s_note.text[sizeof(s_note.text) - 1] = '\0';
        if (s_note.pc) {
            snprintf(s_last, sizeof(s_last), "%.15s at %08" PRIx32 " %08" PRIx32,
                     s_note.text, s_note.pc, s_note.ra);
        } else {
            strlcpy(s_last, s_note.text, sizeof(s_last));
        }
    }
    s_note.magic = 0;                       /* report once */

    __real_otAppNcpInit(instance);

    static esp_timer_handle_t timer;
    const esp_timer_create_args_t args = { .callback = check_cb, .name = "main_c6" };
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, CHECK_US));

    esp_ota_img_states_t state;
    s_trial = esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
              state == ESP_OTA_IMG_PENDING_VERIFY;
    if (s_trial) xTaskCreate(trial_task, "trial", 4096, NULL, 2, NULL);
}

/* ------------------------------------------------------------------ */
/*  Where did it crash?                                                 */
/*  riscv32-esp-elf-addr2line -pfiaC -e ogbridge_radio.elf <addresses>   */
/* ------------------------------------------------------------------ */
void __real_esp_panic_handler(panic_info_t *info);
void __wrap_esp_panic_handler(panic_info_t *info);
void __wrap_esp_panic_handler(panic_info_t *info)
{
    const RvExcFrame *frame = info->frame;
    note(xTaskGetCurrentTaskHandle() ? pcTaskGetName(NULL) : "?",
         (uint32_t)(uintptr_t)info->addr, frame ? (uint32_t)frame->ra : 0);
    __real_esp_panic_handler(info);
}
