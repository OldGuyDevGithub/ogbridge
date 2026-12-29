// Copyright (c) 2026 OldGuyDevelopment

/**
 * ota.c  –  firmware update over WiFi (see ota.h)
 */

#include "ota.h"
#include "radio_board.h"
#include "wifi.h"
#include "zigbee_driver.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "OTA";

#define CHUNK           4096
#define MAX_IDLE_READS  6           /* of 5 s each (httpd recv_wait_timeout) */
#define CHECK_MIN_S     60
#define CHECK_MAX_S     300

/* The description of the app follows the image and the first segment header */
#define DESC_OFFSET     (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))

/* ------------------------------------------------------------------ */
/*  Upload                                                              */
/* ------------------------------------------------------------------ */
static esp_err_t refuse(httpd_req_t *req, const char *status, const char *why)
{
    ESP_LOGW(TAG, "Update refused: %s", why);

    /* Take the rest of the file first: a sender in the middle of an upload
     * would only see the connection break, not the reason. */
    char    rest[512];
    int64_t limit = esp_timer_get_time() + 30 * 1000000LL;
    while (httpd_req_recv(req, rest, sizeof(rest)) > 0 && esp_timer_get_time() < limit) { }

    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr(req, why);
    return ESP_FAIL;                /* closes the connection */
}

/* Read exactly len bytes, tolerating pauses on a weak WiFi */
static bool read_all(httpd_req_t *req, char *buf, size_t len)
{
    size_t got  = 0;
    int    idle = 0;
    while (got < len) {
        int n = httpd_req_recv(req, buf + got, len - got);
        if (n > 0) {
            got += n;
            idle = 0;
        } else if (n != HTTPD_SOCK_ERR_TIMEOUT || ++idle >= MAX_IDLE_READS) {
            return false;
        }
    }
    return true;
}

static const char *check_image(const char *buf, size_t len)
{
    const esp_image_header_t *img  = (const esp_image_header_t *)buf;
    esp_app_desc_t            desc;
    if (len < DESC_OFFSET + sizeof(desc) || img->magic != ESP_IMAGE_HEADER_MAGIC) {
        return "This is not a firmware file";
    }
    memcpy(&desc, buf + DESC_OFFSET, sizeof(desc));
    if (img->chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID ||
        desc.magic_word != ESP_APP_DESC_MAGIC_WORD ||
        strncmp(desc.project_name, esp_app_get_description()->project_name,
                sizeof(desc.project_name)) != 0) {
        return "This is not the firmware of the OG Bridge ESP32-C6 (use ogbridge.bin)";
    }
    ESP_LOGI(TAG, "Receiving version %.32s, built %.16s %.16s", desc.version, desc.date, desc.time);
    return NULL;
}

esp_err_t ota_upload_handler(httpd_req_t *req)
{
    /* A web page cannot send this header to us without asking first, and we
     * never agree.  So no foreign page can make a browser flash the board. */
    char hdr[8];
    if (httpd_req_get_hdr_value_str(req, "X-OGBridge", hdr, sizeof(hdr)) != ESP_OK ||
        strcmp(hdr, "ota") != 0) {
        return refuse(req, "403 Forbidden", "Header 'X-OGBridge: ota' is missing");
    }

    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return refuse(req, "500 Internal Server Error", "No partition for updates");
    if (req->content_len == 0 || req->content_len > part->size) {
        return refuse(req, "400 Bad Request", "File is empty or too large");
    }

    char *buf = malloc(CHUNK);
    if (!buf) return refuse(req, "500 Internal Server Error", "Out of memory");

    esp_ota_handle_t ota  = 0;
    const char      *fail = NULL;
    size_t           done = 0;
    int64_t          t0   = esp_timer_get_time();

    while (done < req->content_len) {
        size_t n = req->content_len - done;
        if (n > CHUNK) n = CHUNK;
        if (!read_all(req, buf, n)) { fail = "Connection lost during the upload"; break; }

        if (done == 0) {
            if ((fail = check_image(buf, n)) != NULL) break;
            /* Sequential: erase sector by sector.  Erasing everything at once
             * would block the board for seconds. */
            if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota) != ESP_OK) {
                fail = "Could not start the update";
                break;
            }
        }
        if (esp_ota_write(ota, buf, n) != ESP_OK) { fail = "Writing to flash failed"; break; }
        done += n;
        vTaskDelay(1);              /* let WiFi and Zigbee catch up */
    }
    free(buf);

    if (!fail) {
        esp_err_t err = esp_ota_end(ota);       /* verifies the checksum */
        ota = 0;
        if (err != ESP_OK) fail = "The file is damaged";
        else if (esp_ota_set_boot_partition(part) != ESP_OK) fail = "Could not activate the update";
    }
    if (fail) {
        if (ota) esp_ota_abort(ota);
        return refuse(req, "400 Bad Request", fail);
    }

    radio_board_try_again();
    ESP_LOGI(TAG, "Update written to %s in %d s, restarting", part->label,
             (int)((esp_timer_get_time() - t0) / 1000000));
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr(req, "Update received, restarting. It is confirmed after about a minute; "
                            "if it does not work, the previous version returns by itself.\n");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  Probation of a new firmware                                         */
/* ------------------------------------------------------------------ */
static esp_ota_img_states_t running_state(void)
{
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(esp_ota_get_running_partition(), &st);
    return st;
}

esp_err_t ota_info_handler(httpd_req_t *req)
{
    /* The id is the start of the SHA-256 of ogbridge.elf, the only thing that
     * differs between two builds of the same commit. */
    char id[9], line[128 + 128];
    esp_app_get_elf_sha256(id, sizeof(id));
    snprintf(line, sizeof(line), "version=%s id=%s partition=%s %s\nradio=%s\n",
             esp_app_get_description()->version, id, esp_ota_get_running_partition()->label,
             running_state() == ESP_OTA_IMG_PENDING_VERIFY ? "on probation" : "confirmed",
             radio_board_text());
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_sendstr(req, line);
}

static void check_task(void *pv)
{
    zigbee_status_t zb;
    int up_s;
    do {
        vTaskDelay(pdMS_TO_TICKS(2000));
        up_s = (int)(esp_timer_get_time() / 1000000);
        if (up_s >= CHECK_MIN_S && wifi_sta_is_connected() && zigbee_get_status(&zb)) {
            esp_ota_mark_app_valid_cancel_rollback();
            ESP_LOGI(TAG, "New firmware works, update confirmed");
            vTaskDelete(NULL);
        }
    } while (up_s < CHECK_MAX_S);

    ESP_LOGE(TAG, "New firmware has no WiFi or no Zigbee radio, going back to the previous one");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_ota_mark_app_invalid_rollback_and_reboot();
    vTaskDelete(NULL);              /* only without a previous firmware */
}

void ota_check_start(void)
{
    if (running_state() != ESP_OTA_IMG_PENDING_VERIFY) return;
    ESP_LOGW(TAG, "New firmware on probation");
    xTaskCreate(check_task, "ota_check", 4096, NULL, 2, NULL);
}
