// Copyright (c) 2026 OldGuyDevelopment

/**
 * crash_note.c  –  see crash_note.h
 *
 * Link option --wrap=esp_panic_handler, see CMakeLists.txt.
 * Decode the addresses with: riscv32-esp-elf-addr2line -pfiaC -e zigbridge.elf <addr...>
 * They are collected by scanning the stack, so some may be leftovers.
 */

#include "crash_note.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_private/panic_internal.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "riscv/rvruntime-frames.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char *TAG = "CRASH";

#define NOTE_MAGIC   0x5A424352u
#define TRACE_LEN    24
#define SCAN_WORDS   768

typedef struct {
    uint32_t magic;
    uint32_t uptime_s;
    uint32_t pc;
    uint32_t trace[TRACE_LEN];
    uint32_t trace_len;
    char     task[configMAX_TASK_NAME_LEN];
    char     reason[96];
} note_t;

static RTC_NOINIT_ATTR note_t s_note;

/* Linker symbols: code in flash and in IRAM */
extern int _text_start, _text_end, _iram_text_start, _iram_text_end;

static bool is_code(uint32_t a)
{
    return (a >= (uint32_t)&_text_start && a < (uint32_t)&_text_end) ||
           (a >= (uint32_t)&_iram_text_start && a < (uint32_t)&_iram_text_end);
}

void __real_esp_panic_handler(panic_info_t *info);
void __wrap_esp_panic_handler(panic_info_t *info);

void __wrap_esp_panic_handler(panic_info_t *info)
{
    const RvExcFrame *frame = info->frame;
    const char *reason = g_panic_abort && g_panic_abort_details ? g_panic_abort_details
                                                                : info->reason;
    memset(&s_note, 0, sizeof(s_note));
    s_note.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    s_note.pc       = (uint32_t)info->addr;
    strlcpy(s_note.reason, reason ? reason : "?", sizeof(s_note.reason));
    if (xTaskGetCurrentTaskHandle()) {
        strlcpy(s_note.task, pcTaskGetName(NULL), sizeof(s_note.task));
    }
    if (frame) {
        s_note.trace[s_note.trace_len++] = frame->ra;
        const uint32_t *sp = (const uint32_t *)(frame->sp & ~3u);
        for (int i = 0; i < SCAN_WORDS && s_note.trace_len < TRACE_LEN; i++) {
            if (!esp_ptr_in_dram(&sp[i])) break;
            if (is_code(sp[i])) {
                s_note.trace[s_note.trace_len++] = sp[i];
            }
        }
    }
    s_note.magic = NOTE_MAGIC;
    __real_esp_panic_handler(info);
}

void crash_note_log(void)
{
    ESP_LOGI(TAG, "Reset reason: %d", (int)esp_reset_reason());
    if (s_note.magic != NOTE_MAGIC) return;
    s_note.magic = 0;                    /* report once */

    s_note.task[sizeof(s_note.task) - 1]     = '\0';
    s_note.reason[sizeof(s_note.reason) - 1] = '\0';
    ESP_LOGE(TAG, "Last run crashed after %" PRIu32 " s in task '%s' at 0x%08" PRIx32 ": %s",
             s_note.uptime_s, s_note.task, s_note.pc, s_note.reason);

    char line[TRACE_LEN * 11 + 1];
    int  n = 0;
    line[0] = '\0';
    for (uint32_t i = 0; i < s_note.trace_len && i < TRACE_LEN; i++) {
        n += snprintf(line + n, sizeof(line) - n, " 0x%08" PRIx32, s_note.trace[i]);
    }
    ESP_LOGE(TAG, "Code addresses:%s", line);
}
