// Copyright (c) 2026 OldGuyDevelopment

/**
 * webserver.c
 *
 * HTTP configuration server with live log streaming.
 *
 * Routes:
 *   GET  /        – three-tab UI: Setup + Logging + Firmware
 *   POST /save    – persist WiFi credentials + peer IP to NVS, reboot
 *   POST /reset   – wipe NVS, reboot into AP setup mode
 *   GET  /logs    – plain-text log chunk  (?from=<byte-offset>)
 *   POST /debug   – toggle debug log level (?en=1 or ?en=0)
 *   GET  /ota     – version of the running firmware
 *   POST /ota     – firmware update (see ota.h)
 *   GET  /link    – how the tunnel is doing, neighbour and route behind it
 *   POST /link    – ?loss=<percent>&secs=<n>: drop packets on purpose (test)
 *   GET  /ping    – ask the coordinator for a sign of life, through the mesh
 *   GET  /status  – one-line Zigbee + virtual link status (polled by the UI)
 *   GET  /radio   – 802.15.4 reception per neighbour, least free stack and heap
 *   POST /radio   – restarts the reception statistics
 *
 *   Captive-portal probes (Android / iOS / Windows) redirect to /
 *   so the "Sign in to network" popup opens automatically.
 */

#include "webserver.h"
#include "log_sink.h"
#include "wifi.h"
#include "zigbee_driver.h"
#include "zb_vlink.h"
#include "udp_comm.h"
#include "bridge_status.h"
#include "ota.h"
#include "radio_diag.h"
#include "esp_http_server.h"
#include "esp_app_desc.h"
#include "esp_idf_version.h"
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

#define LOG_CHUNK_MAX 4096   /* max bytes returned per /logs request */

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
/*  GET /  – two-tab UI (Setup + Logging)                              */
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

    /* In STA mode show the actual assigned IP */
    if (wifi_get_app_mode() == WIFI_APP_MODE_NORMAL) {
        esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        if (netif) {
            esp_netif_ip_info_t ip_info;
            if (esp_netif_get_ip_info(netif, &ip_info) == ESP_OK)
                snprintf(my_ip, sizeof(my_ip), IPSTR, IP2STR(&ip_info.ip));
        }
    }

    /*
     * HTML format string – placeholders in order:
     *   %s  my_ip        (info bar)
     *   %s  peer_ip      (info bar, or "not set")
     *   %s  ssid_stored  (SSID input value)
     *   %s  peer_ip      (peer IP input value)
     *   %s  app version  (firmware tab)
     *   %s  build ID     (firmware tab)
     *   %s  IDF version  (firmware tab)
     */
    static const char html_fmt[] =
        "<!DOCTYPE html><html lang='en'><head>"
        "<meta charset='UTF-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>zigbridge</title>"
        "<style>"
        "body{font-family:sans-serif;max-width:460px;margin:24px auto;padding:0 12px;"
             "background:#111827;color:#e5e7eb;}"
        "h1{color:#60a5fa;border-bottom:1px solid #374151;padding-bottom:8px;"
            "margin-bottom:12px;font-size:1.15em;}"
        ".info{font-size:13px;color:#9ca3af;margin-bottom:14px;}"
        ".info b{color:#60a5fa;}"
        ".tabs{display:flex;border-bottom:1px solid #374151;}"
        ".tab{padding:8px 20px;background:none;border:none;"
              "border-bottom:2px solid transparent;"
              "color:#9ca3af;cursor:pointer;font-size:14px;}"
        ".tab.on{color:#60a5fa;border-bottom-color:#60a5fa;}"
        ".pane{background:#1f2937;border-radius:0 8px 8px 8px;padding:16px;display:none;}"
        ".pane.on{display:block;}"
        "label{display:block;margin:10px 0 4px;font-size:13px;color:#9ca3af;}"
        "input[type=text],input[type=password]{"
            "width:100%%;padding:8px;background:#111827;"
            "border:1px solid #374151;color:#fff;border-radius:4px;"
            "font-size:14px;box-sizing:border-box;}"
        ".btn{padding:9px 14px;border:none;border-radius:4px;font-size:14px;"
              "cursor:pointer;font-weight:600;}"
        ".save{background:#3b82f6;color:#fff;width:100%%;margin-top:12px;display:block;}"
        ".rst{background:#ef4444;color:#fff;width:100%%;margin-top:8px;display:block;}"
        ".sml{background:#374151;color:#d1d5db;padding:4px 10px;font-size:12px;}"
        "#term{background:#030712;color:#a3e635;font-family:monospace;font-size:12px;"
               "padding:10px;height:370px;overflow-y:auto;white-space:pre-wrap;"
               "word-break:break-all;border-radius:4px;}"
        ".lbar{display:flex;align-items:center;gap:12px;margin-bottom:8px;font-size:13px;}"
        ".dot{display:inline-block;width:8px;height:8px;"
              "border-radius:50%%;background:#374151;}"
        ".dot.live{background:#22c55e;}"
        ".dl{color:#9ca3af;display:flex;align-items:center;gap:4px;cursor:pointer;}"
        ".sw{display:inline-block;width:14px;height:14px;border-radius:50%%;vertical-align:middle}"
        "@keyframes blink{50%%{opacity:0}}"
        ".bl{animation:blink 1s step-start infinite}"
        ".blf{animation:blink .25s step-start infinite}"
        "</style></head><body>"
        "<h1>&#127760; zigbridge</h1>"
        "<div class='info'>"
          "Device: <b>%s</b> &nbsp;&#124;&nbsp; Peer ESP: <b>%s</b>"
          "<br><span id='st'>&hellip;</span>"
        "</div>"
        "<div class='tabs'>"
          "<button class='tab on' onclick='tab(0)'>Setup</button>"
          "<button class='tab' onclick='tab(1)'>Logging</button>"
          "<button class='tab' onclick='tab(2)'>Firmware</button>"
          "<button class='tab' onclick='tab(3)'>LED</button>"
        "</div>"
        /* ── Setup tab ── */
        "<div id='p0' class='pane on'>"
          "<form action='/save' method='post'>"
            "<label>WiFi SSID</label>"
            "<input type='text' name='ssid' maxlength='32' required"
                   " value='%s' placeholder='Router SSID'>"
            "<label>WiFi Password</label>"
            "<input type='password' name='pass' maxlength='64'"
                   " placeholder='Leave blank to keep saved'>"
            "<label>Peer ESP IP</label>"
            "<input type='text' name='peer_ip' maxlength='15'"
                   " value='%s' placeholder='192.168.1.x'>"
            "<button type='submit' class='btn save'>"
              "&#128190; Save &amp; Restart"
            "</button>"
          "</form>"
          "<form action='/reset' method='post' style='margin-top:8px'"
                " onsubmit='return confirm(\"Erase all config?\")'>"
            "<button type='submit' class='btn rst'>"
              "&#9888; Erase all settings"
            "</button>"
          "</form>"
        "</div>"
        /* ── Logging tab ── */
        "<div id='p1' class='pane'>"
          "<div class='lbar'>"
            "<span><span class='dot' id='ld'></span> Live</span>"
            "<label class='dl'>"
              "<input type='checkbox' id='dbg' onchange='setDbg(this.checked)'>"
              " Debug"
            "</label>"
            "<button class='btn sml' onclick='clearTerm()'>Clear</button>"
          "</div>"
          "<div id='term'></div>"
        "</div>"
        /* ── Firmware tab ── */
        "<div id='p2' class='pane'>"
          "<table style='width:100%%;border-collapse:collapse;font-size:13px;'>"
            "<tr><td style='color:#9ca3af;padding:6px 0;width:120px'>Version</td>"
                "<td><b style='color:#60a5fa'>%s</b></td></tr>"
            "<tr><td style='color:#9ca3af;padding:6px 0'>Build ID</td>"
                "<td>%s</td></tr>"
            "<tr><td style='color:#9ca3af;padding:6px 0'>ESP-IDF</td>"
                "<td>%s</td></tr>"
          "</table>"
          "<hr style='border-color:#374151;margin:14px 0'>"
          "<p style='font-size:13px;color:#9ca3af;margin-bottom:10px'>"
            "Upload a new <code style='color:#a3e635'>zigbridge.bin</code> to update the device over WiFi."
          "</p>"
          "<div>"
            "<label>Firmware file</label>"
            "<input type='file' id='fw' accept='.bin'"
                   " style='width:100%%;padding:8px;background:#111827;"
                   "border:1px solid #374151;color:#d1d5db;"
                   "border-radius:4px;font-size:13px;box-sizing:border-box;'>"
            "<button id='fb' class='btn save' style='margin-top:12px' onclick='up()'>"
              "&#8593; Upload &amp; Flash"
            "</button>"
          "</div>"
          "<p id='fm' style='font-size:13px;margin-top:10px'></p>"
          "<p style='font-size:11px;color:#6b7280;margin-top:8px'>"
            "Settings and the Zigbee network are kept. If the new firmware does not work, "
            "the previous one returns by itself after five minutes."
          "</p>"
        "</div>"
        /* ── LED Mapping tab ── */
        "<div id='p3' class='pane'>"
          "<table style='width:100%%;border-collapse:collapse;font-size:13px;'>"
            "<thead><tr style='border-bottom:1px solid #374151'>"
              "<th style='text-align:left;padding:6px 0;color:#9ca3af;width:40px'>LED</th>"
              "<th style='text-align:left;padding:6px 0;color:#9ca3af;width:140px'>Pattern</th>"
              "<th style='text-align:left;padding:6px 0;color:#9ca3af'>State</th>"
            "</tr></thead>"
            "<tbody>"
              "<tr style='border-bottom:1px solid #1f2937'>"
                "<td style='padding:7px 0'><span class='sw bl' style='background:#3b82f6'></span></td>"
                "<td style='padding:7px 0;color:#9ca3af'>Slow blink &bull; 1&thinsp;Hz</td>"
                "<td style='padding:7px 0'>AP setup mode &ndash; connect to <code style='color:#a3e635'>zigbridge-XXXXXX</code></td>"
              "</tr>"
              "<tr style='border-bottom:1px solid #1f2937'>"
                "<td style='padding:7px 0'><span class='sw blf' style='background:#eab308'></span></td>"
                "<td style='padding:7px 0;color:#9ca3af'>Fast blink &bull; 4&thinsp;Hz</td>"
                "<td style='padding:7px 0'>WiFi connecting</td>"
              "</tr>"
              "<tr style='border-bottom:1px solid #1f2937'>"
                "<td style='padding:7px 0'><span class='sw blf' style='background:#06b6d4'></span></td>"
                "<td style='padding:7px 0;color:#9ca3af'>Fast blink &bull; 4&thinsp;Hz</td>"
                "<td style='padding:7px 0'>Zigbee steering scan in progress</td>"
              "</tr>"
              "<tr style='border-bottom:1px solid #1f2937'>"
                "<td style='padding:7px 0'><span class='sw bl' style='background:#ef4444'></span></td>"
                "<td style='padding:7px 0;color:#9ca3af'>Slow blink &bull; 1&thinsp;Hz</td>"
                "<td style='padding:7px 0'>Not on Zigbee network &ndash; retrying every 5&thinsp;s</td>"
              "</tr>"
              "<tr style='border-bottom:1px solid #1f2937'>"
                "<td style='padding:7px 0'><span class='sw' style='background:#22c55e'></span></td>"
                "<td style='padding:7px 0;color:#9ca3af'>Solid</td>"
                "<td style='padding:7px 0'>WiFi + Zigbee up &ndash; tunnel ready</td>"
              "</tr>"
              "<tr>"
                "<td style='padding:7px 0'><span class='sw' style='background:#a855f7'></span></td>"
                "<td style='padding:7px 0;color:#9ca3af'>80&thinsp;ms flash</td>"
                "<td style='padding:7px 0'>Zigbee / UDP frame forwarded</td>"
              "</tr>"
            "</tbody>"
          "</table>"
          "<hr style='border-color:#374151;margin:14px 0'>"
          "<p style='font-size:12px;color:#9ca3af;margin:0 0 6px'><b style='color:#e5e7eb'>Button (GPIO 1)</b></p>"
          "<table style='width:100%%;border-collapse:collapse;font-size:13px;'>"
            "<tr style='border-bottom:1px solid #1f2937'>"
              "<td style='color:#9ca3af;padding:6px 0;width:130px'>Hold 5 &ndash; 10&thinsp;s</td>"
              "<td>Join network / open it for joining (180&thinsp;s)</td>"
            "</tr>"
            "<tr>"
              "<td style='color:#9ca3af;padding:6px 0'>&ge;&thinsp;10&thinsp;s</td>"
              "<td>Factory reset (wipes WiFi + Zigbee)</td>"
            "</tr>"
          "</table>"
        "</div>"
        "<script>"
        "var T=document.querySelectorAll('.tab'),"
            "P=document.querySelectorAll('.pane'),tmr=null,off=0;"
        "function tab(i){"
          "T.forEach(function(t,j){t.classList.toggle('on',j==i)});"
          "P.forEach(function(p,j){p.classList.toggle('on',j==i)});"
          "if(i==1&&!tmr)sched();"
        "}"
        "function sched(){tmr=setTimeout(async function(){await poll();sched();},700);}"
        "async function poll(){"
          "try{"
            "var r=await fetch('/logs?from='+off);"
            "if(!r.ok){dot(0);return;}"
            "var txt=await r.text();"
            "if(!txt.length){dot(0);return;}"
            "off+=txt.length;"
            "dot(1);"
            "var t=document.getElementById('term'),"
                "d=document.getElementById('dbg').checked;"
            "txt.split('\\n').forEach(function(l){"
              "if(!d&&/^D \\(\\d/.test(l))return;"
              "t.textContent+=l+'\\n';"
            "});"
            "t.scrollTop=t.scrollHeight;"
          "}catch(e){dot(0);}"
        "}"
        "function dot(on){"
          "document.getElementById('ld').className='dot'+(on?' live':'');"
        "}"
        "async function st(){"
          "try{var r=await fetch('/status');"
          "if(r.ok)document.getElementById('st').textContent=await r.text();}catch(e){}"
          "setTimeout(st,3000);"
        "}"
        "st();"
        "function up(){"
          "var f=document.getElementById('fw').files[0],m=document.getElementById('fm'),"
              "b=document.getElementById('fb'),x=new XMLHttpRequest();"
          "if(!f){m.textContent='Choose a file first';return;}"
          "b.disabled=true;"
          "x.open('POST','/ota');x.setRequestHeader('X-Zigbridge','ota');"
          "x.upload.onprogress=function(e){m.textContent=Math.round(100*e.loaded/e.total)+' %%';};"
          "x.onload=function(){m.textContent=x.responseText;b.disabled=false;};"
          "x.onerror=function(){m.textContent='Connection lost, try again';b.disabled=false;};"
          "x.send(f);"
        "}"
        "function clearTerm(){document.getElementById('term').textContent='';}"
        "async function setDbg(en){"
          "await fetch('/debug?en='+(en?'1':'0'),{method:'POST'});"
        "}"
        "</script></body></html>";

    size_t buf_size = sizeof(html_fmt) + sizeof(my_ip) + sizeof(ssid_stored)
                      + 2 * sizeof(peer_ip) + 64;
    char *page = malloc(buf_size);
    if (!page) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    snprintf(page, buf_size, html_fmt,
             my_ip,
             peer_ip[0] ? peer_ip : "not set",
             ssid_stored,
             peer_ip,
             esp_app_get_description()->version,
             esp_app_get_elf_sha256_str(),
             esp_get_idf_version());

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
        "<style>body{font-family:sans-serif;text-align:center;padding:60px;"
        "background:#111827;color:#e5e7eb}</style>"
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
        "<style>body{font-family:sans-serif;text-align:center;padding:60px;"
        "background:#111827;color:#e5e7eb}</style>"
        "</head><body>"
        "<h2>&#9888; Settings erased – rebooting into setup mode&hellip;</h2>"
        "</body></html>");

    vTaskDelay(pdMS_TO_TICKS(600));
    esp_restart();
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  GET /logs  – stream buffered log output to browser                 */
/* ------------------------------------------------------------------ */
static esp_err_t get_logs(httpd_req_t *req)
{
    /* Parse ?from=N  (byte offset the client has already seen) */
    size_t from = 0;
    char   query[32] = { 0 };
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char val[16] = { 0 };
        if (httpd_query_key_value(query, "from", val, sizeof(val)) == ESP_OK)
            from = (size_t)strtoul(val, NULL, 10);
    }

    char *buf = malloc(LOG_CHUNK_MAX);
    if (!buf) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    size_t n = log_sink_read(from, buf, LOG_CHUNK_MAX);

    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, buf, (ssize_t)n);
    free(buf);
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  GET /status  – Zigbee + virtual link state as one line of text      */
/* ------------------------------------------------------------------ */
static esp_err_t get_status(httpd_req_t *req)
{
    char line[200];
    zigbee_status_t  zb;
    zb_vlink_stats_t vs;
    uint16_t         peer = 0xFFFE;
    bool             peer_known = zb_vlink_get_peer(&peer);
    zb_vlink_get_stats(&vs);

    int n;
    if (!zigbee_get_status(&zb)) {
        n = snprintf(line, sizeof(line), "Zigbee: starting");
    } else if (!zb.joined) {
        n = snprintf(line, sizeof(line), "Zigbee: not joined");
    } else {
        n = snprintf(line, sizeof(line), "Zigbee: 0x%04x PAN 0x%04x ch %u",
                     zb.short_addr, zb.pan_id, zb.channel);
    }
    snprintf(line + n, sizeof(line) - n,
             " | Link: %s, peer %s%04x | tx %lu/%lu bc, rx %lu, drop %lu, fail %lu",
             zb_vlink_is_link_up() ? "UP" : "down",
             peer_known ? "0x" : "?", peer_known ? peer : 0,
             (unsigned long)vs.tx_unicast, (unsigned long)vs.tx_broadcast,
             (unsigned long)vs.rx_injected, (unsigned long)vs.rx_dropped,
             (unsigned long)(vs.tx_fail + vs.tx_queue_full));

    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_sendstr(req, line);
}

/* ------------------------------------------------------------------ */
/*  /link and /ping  – state and test of the tunnel                     */
/* ------------------------------------------------------------------ */
static esp_err_t send_text(httpd_req_t *req, const char *text)
{
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_sendstr(req, text);
}

static esp_err_t get_link(httpd_req_t *req)
{
    char                 text[480];
    zigbee_status_t      zb;
    udp_comm_stats_t     u;
    zb_vlink_nwk_state_t nwk;

    udp_comm_get_stats(&u);
    int n = snprintf(text, sizeof(text),
                     "link=%s peer_confirms=%s last_packet_ms=%ld\n"
                     "sent=%lu repeated=%lu lost=%lu received_twice=%lu slowest_ms=%lu queued=%lu\n"
                     "trouble=%s mean_ms=%lu missed_messages=%lu wifi_dbm=%d\n",
                     zb_vlink_is_link_up() ? "UP" : "down", u.peer_acks ? "yes" : "no",
                     (long)u.silent_ms, (unsigned long)u.sent, (unsigned long)u.retries,
                     (unsigned long)u.lost, (unsigned long)u.duplicates,
                     (unsigned long)u.slowest_ms, (unsigned long)u.queued,
                     u.trouble ? "yes" : "no", (unsigned long)u.mean_ms,
                     (unsigned long)bridge_status_missed(), wifi_get_rssi());
    if (zigbee_get_status(&zb) && n > 0 && (size_t)n < sizeof(text)) {
        zb_vlink_get_nwk_state(&nwk);
        snprintf(text + n, sizeof(text) - n, "neighbour=%s age=%u cost=%u coordinator_via=0x%04x\n",
                 nwk.peer_is_neighbour ? "yes" : "no", nwk.peer_age, nwk.peer_cost,
                 nwk.coordinator_via);
    }
    return send_text(req, text);
}

static esp_err_t post_link(httpd_req_t *req)
{
    char query[32] = { 0 }, loss[8] = { 0 }, secs[8] = { 0 };
    httpd_req_get_url_query_str(req, query, sizeof(query));
    if (httpd_query_key_value(query, "loss", loss, sizeof(loss)) == ESP_OK) {
        httpd_query_key_value(query, "secs", secs, sizeof(secs));
        long p = strtol(loss, NULL, 10), s = strtol(secs, NULL, 10);
        udp_comm_simulate_loss(p < 0 ? 0 : p > 100 ? 100 : (uint8_t)p,
                               s < 0 ? 0 : s > 600 ? 600 : (uint32_t)s);
    }
    return get_link(req);
}

static esp_err_t get_ping(httpd_req_t *req)
{
    char text[48];
    int  ms = zigbee_ping_coordinator();
    if (ms >= 0) snprintf(text, sizeof(text), "ok %d ms\n", ms);
    else         snprintf(text, sizeof(text), "no answer\n");
    return send_text(req, text);
}

/* ------------------------------------------------------------------ */
/*  /radio  – 802.15.4 reception statistics                             */
/* ------------------------------------------------------------------ */
static esp_err_t get_radio(httpd_req_t *req)
{
    static char report[4096];                   /* one HTTP task, no reentry */
    zigbee_status_t zb;

    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    if (!zigbee_get_status(&zb)) return httpd_resp_sendstr(req, "Zigbee: starting");
    radio_diag_report(report, sizeof(report));
    return httpd_resp_sendstr(req, report);
}

static esp_err_t post_radio(httpd_req_t *req)
{
    zigbee_status_t zb;
    if (zigbee_get_status(&zb)) radio_diag_reset();
    return get_radio(req);
}

/* ------------------------------------------------------------------ */
/*  POST /debug  – toggle debug-level logging (?en=1 or ?en=0)        */
/* ------------------------------------------------------------------ */
static esp_err_t post_debug(httpd_req_t *req)
{
    char query[16] = { 0 };
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char val[4] = { 0 };
        if (httpd_query_key_value(query, "en", val, sizeof(val)) == ESP_OK)
            log_sink_set_debug(val[0] == '1');
    }
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr(req, log_sink_debug_enabled() ? "1" : "0");
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  Public API                                                          */
/* ------------------------------------------------------------------ */
void start_webserver(void)
{
    httpd_config_t cfg   = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 24;
    cfg.stack_size       = 10240;     /* /ping runs the Zigbee stack */
    cfg.lru_purge_enable = true;

    httpd_handle_t server = NULL;
    if (httpd_start(&server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP server");
        return;
    }

    httpd_uri_t u_root  = { .uri = "/",      .method = HTTP_GET,  .handler = get_root   };
    httpd_uri_t u_save  = { .uri = "/save",  .method = HTTP_POST, .handler = post_save  };
    httpd_uri_t u_reset = { .uri = "/reset", .method = HTTP_POST, .handler = post_reset };
    httpd_uri_t u_logs  = { .uri = "/logs",  .method = HTTP_GET,  .handler = get_logs   };
    httpd_uri_t u_debug = { .uri = "/debug", .method = HTTP_POST, .handler = post_debug };
    httpd_uri_t u_ota   = { .uri = "/ota",   .method = HTTP_POST, .handler = ota_upload_handler };
    httpd_uri_t u_ota_i = { .uri = "/ota",   .method = HTTP_GET,  .handler = ota_info_handler   };
    httpd_uri_t u_link  = { .uri = "/link",  .method = HTTP_GET,  .handler = get_link   };
    httpd_uri_t u_loss  = { .uri = "/link",  .method = HTTP_POST, .handler = post_link  };
    httpd_uri_t u_ping  = { .uri = "/ping",  .method = HTTP_GET,  .handler = get_ping   };
    httpd_uri_t u_stat  = { .uri = "/status", .method = HTTP_GET, .handler = get_status };

    httpd_uri_t u_radio_get = { .uri = "/radio", .method = HTTP_GET,  .handler = get_radio  };
    httpd_uri_t u_radio_set = { .uri = "/radio", .method = HTTP_POST, .handler = post_radio };

    httpd_uri_t u_gen204   = { .uri = "/generate_204",        .method = HTTP_GET, .handler = redirect_root };
    httpd_uri_t u_ncsi     = { .uri = "/ncsi.txt",            .method = HTTP_GET, .handler = redirect_root };
    httpd_uri_t u_conn     = { .uri = "/connecttest.txt",     .method = HTTP_GET, .handler = redirect_root };
    httpd_uri_t u_hotspot  = { .uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = redirect_root };
    httpd_uri_t u_success  = { .uri = "/success.txt",         .method = HTTP_GET, .handler = redirect_root };
    httpd_uri_t u_redirect = { .uri = "/redirect",            .method = HTTP_GET, .handler = redirect_root };

    httpd_register_uri_handler(server, &u_root);
    httpd_register_uri_handler(server, &u_save);
    httpd_register_uri_handler(server, &u_reset);
    httpd_register_uri_handler(server, &u_logs);
    httpd_register_uri_handler(server, &u_debug);
    httpd_register_uri_handler(server, &u_ota);
    httpd_register_uri_handler(server, &u_ota_i);
    httpd_register_uri_handler(server, &u_link);
    httpd_register_uri_handler(server, &u_loss);
    httpd_register_uri_handler(server, &u_ping);
    httpd_register_uri_handler(server, &u_stat);
    httpd_register_uri_handler(server, &u_radio_get);
    httpd_register_uri_handler(server, &u_radio_set);
    httpd_register_uri_handler(server, &u_gen204);
    httpd_register_uri_handler(server, &u_ncsi);
    httpd_register_uri_handler(server, &u_conn);
    httpd_register_uri_handler(server, &u_hotspot);
    httpd_register_uri_handler(server, &u_success);
    httpd_register_uri_handler(server, &u_redirect);

    ESP_LOGI(TAG, "Webserver ready (captive portal active)");
}
