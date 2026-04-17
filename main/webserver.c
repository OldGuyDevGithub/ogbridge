/**
 * webserver.c
 *
 * HTTP configuration server.
 *
 * Routes:
 *   GET  /        – config page with WiFi credentials + peer IP form
 *   POST /save    – persist to NVS, reboot
 *   POST /reset   – wipe NVS, reboot into AP mode
 *
 *   Captive-portal probes (Android / iOS / Windows) are redirected to /
 *   so the "Sign in to network" popup opens automatically.
 */

#include "webserver.h"
#include "wifi.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "nvs.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

static const char *TAG = "WEBSERVER";

/* ------------------------------------------------------------------ */
/*  Helpers                                                             */
/* ------------------------------------------------------------------ */
static void url_decode(char *dst, const char *src, size_t dst_size)
{
    char *d       = dst;
    const char *s = src;
    while (*s && (size_t)(d - dst) < dst_size - 1) {
        if (*s == '+') {
            *d++ = ' '; s++;
        } else if (*s == '%' && isxdigit((unsigned char)s[1])
                             && isxdigit((unsigned char)s[2])) {
            char hex[3] = { s[1], s[2], '\0' };
            *d++ = (char)strtol(hex, NULL, 16);
            s += 3;
        } else {
            *d++ = *s++;
        }
    }
    *d = '\0';
}

static void form_get(const char *body, const char *key,
                     char *value, size_t val_size)
{
    char search[48];
    snprintf(search, sizeof(search), "%s=", key);
    const char *pos = strstr(body, search);
    if (!pos) { value[0] = '\0'; return; }
    pos += strlen(search);
    const char *end = strchr(pos, '&');
    size_t len = end ? (size_t)(end - pos) : strlen(pos);
    if (len >= val_size) len = val_size - 1;
    char encoded[256] = { 0 };
    memcpy(encoded, pos, len);
    url_decode(value, encoded, val_size);
}

/* ------------------------------------------------------------------ */
/*  GET /  – configuration page                                         */
/* ------------------------------------------------------------------ */
static esp_err_t get_root(httpd_req_t *req)
{
    char ssid_stored[33] = "";
    char peer_ip[16]     = "";
    char my_ip[16]       = "192.168.4.1";

    nvs_handle_t nvs_h;
    if (nvs_open("zb_cfg", NVS_READONLY, &nvs_h) == ESP_OK) {
        size_t len = sizeof(ssid_stored);
        nvs_get_str(nvs_h, "wifi_ssid", ssid_stored, &len);
        len = sizeof(peer_ip);
        nvs_get_str(nvs_h, "peer_ip", peer_ip, &len);
        nvs_close(nvs_h);
    }

    /* In STA mode show the actual IP (useful for bookmarking) */
    if (wifi_get_app_mode() == WIFI_APP_MODE_NORMAL) {
        esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (netif) {
            esp_netif_ip_info_t ip_info;
            if (esp_netif_get_ip_info(netif, &ip_info) == ESP_OK)
                snprintf(my_ip, sizeof(my_ip), IPSTR, IP2STR(&ip_info.ip));
        }
    }

    /* Build the full page into a heap buffer */
    static const char html_fmt[] =
        "<!DOCTYPE html><html lang='en'><head>"
        "<meta charset='UTF-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>zigbridge setup</title>"
        "<style>"
        "body{font-family:sans-serif;max-width:420px;margin:32px auto;"
             "padding:0 16px;background:#f5f7fa;color:#222;}"
        "h1{font-size:1.3rem;border-bottom:2px solid #3b82f6;padding-bottom:6px;}"
        ".card{background:#fff;border-radius:8px;padding:18px;"
              "margin-bottom:16px;box-shadow:0 1px 4px rgba(0,0,0,.12);}"
        ".info{font-size:13px;color:#555;margin:0 0 4px;}"
        ".info b{color:#3b82f6;}"
        "label{display:block;margin:14px 0 4px;font-weight:600;font-size:14px;}"
        "input[type=text],input[type=password]{"
              "width:100%%;padding:9px 10px;border:1px solid #cbd5e0;"
              "border-radius:4px;box-sizing:border-box;font-size:15px;}"
        "input:focus{outline:none;border-color:#3b82f6;"
                    "box-shadow:0 0 0 3px rgba(59,130,246,.25);}"
        ".btn{display:block;width:100%%;padding:11px;margin-top:14px;"
              "border:none;border-radius:5px;font-size:15px;"
              "cursor:pointer;color:#fff;font-weight:600;}"
        ".save{background:#3b82f6;}.save:hover{background:#2563eb;}"
        ".rst{background:#ef4444;margin-top:8px;}.rst:hover{background:#dc2626;}"
        "p.note{font-size:12px;color:#888;margin:6px 0 0;}"
        "</style></head><body>"
        "<h1>&#127760; zigbridge</h1>"
        "<div class='card'>"
        "<p class='info'>This page: <b>http://%s/</b></p>"  /* my_ip */
        "<p class='info'>Peer IP stored: <b>%s</b></p>"     /* peer_ip */
        "</div>"
        "<div class='card'>"
        "<form action='/save' method='post'>"
        "<label>Home WiFi network name (SSID)</label>"
        "<input type='text' name='ssid' maxlength='32' required"
               " placeholder='Your router SSID' value='%s'>"  /* ssid_stored */
        "<label>Home WiFi password</label>"
        "<input type='password' name='pass' maxlength='64'"
               " placeholder='Leave blank to keep saved password'>"
        "<label>Peer ESP IP address</label>"
        "<input type='text' name='peer_ip' maxlength='15'"
               " placeholder='192.168.1.x' value='%s'>"       /* peer_ip again */
        "<button type='submit' class='btn save'>&#128190;&nbsp;Save &amp; Restart</button>"
        "</form>"
        "<p class='note'>The device reboots after saving and connects to your router.</p>"
        "</div>"
        "<div class='card'>"
        "<form action='/reset' method='post'>"
        "<button type='submit' class='btn rst'>&#9888;&nbsp;Erase all settings</button>"
        "</form>"
        "<p class='note'>Wipes WiFi credentials and peer IP, reboots into setup mode.</p>"
        "</div>"
        "</body></html>";

    /* four %s placeholders: my_ip, peer_ip (status), ssid_stored, peer_ip (form) */
    size_t buf_size = sizeof(html_fmt) + sizeof(my_ip) + sizeof(ssid_stored)
                      + 2 * sizeof(peer_ip);
    char *page = malloc(buf_size);
    if (!page) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    snprintf(page, buf_size, html_fmt,
             my_ip, peer_ip[0] ? peer_ip : "not set",
             ssid_stored, peer_ip);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, page, HTTPD_RESP_USE_STRLEN);
    free(page);
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  Captive-portal redirect – Android / iOS / Windows probes           */
/* ------------------------------------------------------------------ */
static esp_err_t redirect_root(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  POST /save                                                          */
/* ------------------------------------------------------------------ */
static esp_err_t post_save(httpd_req_t *req)
{
    char body[384] = { 0 };
    int  n         = httpd_req_recv(req, body, sizeof(body) - 1);
    if (n <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Empty body");
        return ESP_FAIL;
    }
    body[n] = '\0';

    char ssid[33]    = { 0 };
    char pass[65]    = { 0 };
    char peer_ip[16] = { 0 };

    form_get(body, "ssid",    ssid,    sizeof(ssid));
    form_get(body, "pass",    pass,    sizeof(pass));
    form_get(body, "peer_ip", peer_ip, sizeof(peer_ip));

    if (strlen(ssid) == 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "SSID required");
        return ESP_FAIL;
    }

    nvs_handle_t nvs_h;
    ESP_ERROR_CHECK(nvs_open("zb_cfg", NVS_READWRITE, &nvs_h));
    nvs_set_str(nvs_h, "wifi_ssid", ssid);
    if (strlen(pass) > 0)
        nvs_set_str(nvs_h, "wifi_pass", pass);
    if (strlen(peer_ip) > 0)
        nvs_set_str(nvs_h, "peer_ip", peer_ip);
    nvs_commit(nvs_h);
    nvs_close(nvs_h);

    ESP_LOGI(TAG, "Saved SSID='%s' peer='%s' – rebooting", ssid, peer_ip);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req,
        "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
        "<style>body{font-family:sans-serif;text-align:center;padding:60px}</style>"
        "</head><body>"
        "<h2>&#10003; Saved – rebooting&hellip;</h2>"
        "<p>The device will now connect to your WiFi network.</p>"
        "</body></html>");

    vTaskDelay(pdMS_TO_TICKS(600));
    esp_restart();
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  POST /reset                                                         */
/* ------------------------------------------------------------------ */
static esp_err_t post_reset(httpd_req_t *req)
{
    nvs_handle_t nvs_h;
    if (nvs_open("zb_cfg", NVS_READWRITE, &nvs_h) == ESP_OK) {
        nvs_erase_all(nvs_h);
        nvs_commit(nvs_h);
        nvs_close(nvs_h);
    }
    ESP_LOGI(TAG, "Config erased – rebooting");

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr(req,
        "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
        "<style>body{font-family:sans-serif;text-align:center;padding:60px}</style>"
        "</head><body>"
        "<h2>&#9888; Settings erased – rebooting into setup mode&hellip;</h2>"
        "</body></html>");

    vTaskDelay(pdMS_TO_TICKS(600));
    esp_restart();
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void start_webserver(void)
{
    httpd_config_t cfg    = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers  = 12;
    cfg.lru_purge_enable  = true;

    httpd_handle_t server = NULL;
    if (httpd_start(&server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP server");
        return;
    }

    /* Main config page */
    httpd_uri_t u_root  = { .uri = "/",      .method = HTTP_GET,  .handler = get_root     };
    httpd_uri_t u_save  = { .uri = "/save",  .method = HTTP_POST, .handler = post_save    };
    httpd_uri_t u_reset = { .uri = "/reset", .method = HTTP_POST, .handler = post_reset   };

    /* Captive-portal probes – Android, iOS, Windows all use different URLs */
    httpd_uri_t u_gen204    = { .uri = "/generate_204",          .method = HTTP_GET, .handler = redirect_root };
    httpd_uri_t u_ncsi      = { .uri = "/ncsi.txt",              .method = HTTP_GET, .handler = redirect_root };
    httpd_uri_t u_conn      = { .uri = "/connecttest.txt",       .method = HTTP_GET, .handler = redirect_root };
    httpd_uri_t u_hotspot   = { .uri = "/hotspot-detect.html",   .method = HTTP_GET, .handler = redirect_root };
    httpd_uri_t u_success   = { .uri = "/success.txt",           .method = HTTP_GET, .handler = redirect_root };
    httpd_uri_t u_redirect  = { .uri = "/redirect",              .method = HTTP_GET, .handler = redirect_root };

    httpd_register_uri_handler(server, &u_root);
    httpd_register_uri_handler(server, &u_save);
    httpd_register_uri_handler(server, &u_reset);
    httpd_register_uri_handler(server, &u_gen204);
    httpd_register_uri_handler(server, &u_ncsi);
    httpd_register_uri_handler(server, &u_conn);
    httpd_register_uri_handler(server, &u_hotspot);
    httpd_register_uri_handler(server, &u_success);
    httpd_register_uri_handler(server, &u_redirect);

    ESP_LOGI(TAG, "Webserver ready (captive portal active)");
}