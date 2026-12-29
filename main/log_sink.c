// Copyright (c) 2026 OldGuyDevelopment

/**
 * log_sink.c
 *
 * Installs a vprintf hook that tees every log line into a 16 KB ring buffer
 * while still forwarding to the original output (UART).  ANSI colour escape
 * sequences are stripped before storing so the browser sees clean plain text.
 *
 * The buffer survives every restart except a loss of power, so the lines before
 * a crash are still there afterwards.
 *
 * The HTTP /logs endpoint reads from this buffer using a monotonic byte
 * offset so clients can poll for new content without resending old data.
 *
 * Debug-level output for the UDP, ZIGBEE, VLINK and RADIO tags is toggled at
 * runtime via log_sink_set_debug(); the tags default to INFO on boot.
 */

#include "log_sink.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

#define BUF_SIZE (16 * 1024)
#define KEPT     0x4C4F4731u

/* Not cleared at the start.  s_check guards s_total against random contents. */
static __NOINIT_ATTR char            s_buf[BUF_SIZE];
static __NOINIT_ATTR volatile size_t s_total;   /* monotonic bytes written */
static __NOINIT_ATTR volatile size_t s_check;   /* s_total ^ KEPT */
static SemaphoreHandle_t  s_mutex;
static vprintf_like_t     s_orig;
static volatile bool      s_debug = false;

/* ------------------------------------------------------------------ */
/*  vprintf replacement                                                 */
/* ------------------------------------------------------------------ */
static int sink_vprintf(const char *fmt, va_list args)
{
    char tmp[256];

    /* Format into tmp without consuming the original args */
    va_list copy;
    va_copy(copy, args);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, copy);
    va_end(copy);

    if (n > 0) {
        /* Strip ANSI escape sequences (colour codes added by ESP-IDF) */
        char clean[256];
        const char *r   = tmp;
        char       *w   = clean;
        const char *lim = clean + sizeof(clean) - 1;
        while (*r && w < lim) {
            if (*r == '\033' && *(r + 1) == '[') {
                r += 2;
                while (*r && *r != 'm') r++;
                if (*r) r++;   /* skip 'm' */
            } else {
                *w++ = *r++;
            }
        }
        *w = '\0';
        size_t slen = (size_t)(w - clean);

        if (slen > 0 && s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            for (size_t i = 0; i < slen; i++) {
                s_buf[s_total % BUF_SIZE] = clean[i];
                s_total++;
            }
            s_check = s_total ^ KEPT;
            xSemaphoreGive(s_mutex);
        }
    }

    /* Forward to original handler (UART serial output) */
    return s_orig(fmt, args);
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void log_sink_init(void)
{
    esp_reset_reason_t why = esp_reset_reason();
    if (why == ESP_RST_POWERON || why == ESP_RST_BROWNOUT || (s_total ^ KEPT) != s_check) {
        memset(s_buf, 0, sizeof(s_buf));
        s_total = 0;
        s_check = KEPT;
    }
    s_mutex = xSemaphoreCreateMutex();
    s_orig  = esp_log_set_vprintf(sink_vprintf);
    if (s_total) ESP_LOGW("LOG", "======== restarted (reason %d), older lines above ========", (int)why);
}

size_t log_sink_total(void)
{
    return s_total;
}

size_t log_sink_read(size_t *next, char *dst, size_t max_len)
{
    if (max_len == 0) return 0;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    size_t total = s_total;
    size_t from  = *next > total ? 0 : *next;   /* the reader is from before a power cut */

    /* Can only serve the last BUF_SIZE bytes; silently advance `from` if needed */
    if (total - from > BUF_SIZE) from = total - BUF_SIZE;

    size_t avail = total - from;
    if (avail > max_len) avail = max_len;

    size_t start = from % BUF_SIZE;
    if (start + avail <= BUF_SIZE) {
        memcpy(dst, s_buf + start, avail);
    } else {
        size_t first = BUF_SIZE - start;
        memcpy(dst, s_buf + start, first);
        memcpy(dst + first, s_buf, avail - first);
    }
    xSemaphoreGive(s_mutex);
    *next = from + avail;
    return avail;
}

void log_sink_set_debug(bool enable)
{
    s_debug = enable;
    esp_log_level_set("UDP",    enable ? ESP_LOG_DEBUG : ESP_LOG_INFO);
    esp_log_level_set("ZIGBEE", enable ? ESP_LOG_DEBUG : ESP_LOG_INFO);
    esp_log_level_set("VLINK",  enable ? ESP_LOG_DEBUG : ESP_LOG_INFO);
    esp_log_level_set("RADIO",  enable ? ESP_LOG_DEBUG : ESP_LOG_INFO);
}

bool log_sink_debug_enabled(void)
{
    return s_debug;
}
