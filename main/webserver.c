// Copyright (c) 2026 OldGuyDevelopment

/**
 * webserver.c
 *
 * HTTP configuration server with live log streaming.
 *
 * Routes:
 *   GET  /        – three-tab UI: Setup + Logging + Firmware
 *   GET  /networks – networks found, stored name, why the last try failed (JSON)
 *   POST /networks – searches again first (about 3 s)
 *   POST /save    – persist WiFi credentials + peer IP to NVS, reboot
 *   POST /reset   – wipe NVS, reboot into AP setup mode
 *   GET  /logs    – plain-text log chunk  (?from=<byte-offset>), the header
 *                   X-Log-Next holds the offset for the next request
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
#include "wifi_setup.h"
#include "zigbee_driver.h"
#include "zb_vlink.h"
#include "udp_comm.h"
#include "bridge_status.h"
#include "ota.h"
#include "radio_board.h"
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

static const char *TAG = "WEBSERVER";

#define LOG_CHUNK_MAX 4096   /* max bytes returned per /logs request */

/* ------------------------------------------------------------------ */
/*  GET /favicon.svg  -  the logo in the browser tab                    */
/* ------------------------------------------------------------------ */
static esp_err_t get_favicon(httpd_req_t *req)
{
    static const char svg[] =
        "<svg xmlns='http://www.w3.org/2000/svg' viewBox='-4 -51 184 184' fill='none' "
        "stroke-linecap='round'><rect x='-4' y='-51' width='184' height='184' rx='36' "
        "fill='#14233b'/><g stroke='#fff' stroke-width='5'><path d='M41 56C61-8 115-8 135 56M41 "
        "56H135'/><path stroke-width='3' d='M72 17V56M88 9V56M104 17V56'/></g><g "
        "stroke='#ff7a2f' stroke-width='5'><path d='M27 42a19 19 0 0 0 0 28M16 31a35 35 0 0 0 0 "
        "50M149 42a19 19 0 0 1 0 28M160 31a35 35 0 0 1 0 50'/><circle cx='41' cy='56' r='8' "
        "fill='#14233b' stroke-width='4'/><circle cx='135' cy='56' r='8' fill='#14233b' "
        "stroke-width='4'/></g></svg>";
    httpd_resp_set_type(req, "image/svg+xml");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, svg, sizeof(svg) - 1);
}

/* ------------------------------------------------------------------ */
/*  GET /  – two-tab UI (Setup + Logging)                              */
/* ------------------------------------------------------------------ */
static esp_err_t get_root(httpd_req_t *req)
{
    char peer_ip[16] = "";
    char my_ip[16]   = "192.168.4.1";

    nvs_handle_t nvs_h;
    if (nvs_open("zb_cfg", NVS_READONLY, &nvs_h) == ESP_OK) {
        size_t len = sizeof(peer_ip);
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
     *   %s  peer_ip      (peer IP input value)
     *   %s  app version  (firmware tab)
     *   %s  build ID     (firmware tab)
     *   %s  IDF version  (firmware tab)
     */
    static const char html_fmt[] =
        "<!DOCTYPE html><html lang='en'><head>"
        "<meta charset='UTF-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>OG Bridge</title>"
        "<link rel='icon' type='image/svg+xml' href='/favicon.svg'>"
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
        "input[type=text],input[type=password],select{"
            "width:100%%;padding:8px;background:#111827;"
            "border:1px solid #374151;color:#fff;border-radius:4px;"
            "font-size:14px;box-sizing:border-box;}"
        ".btn{padding:9px 14px;border:none;border-radius:4px;font-size:14px;"
              "cursor:pointer;font-weight:600;}"
        ".save{background:#3b82f6;color:#fff;width:100%%;margin-top:12px;display:block;}"
        ".rst{background:#ef4444;color:#fff;width:100%%;margin-top:8px;display:block;}"
        ".sml{background:#374151;color:#d1d5db;padding:4px 10px;font-size:12px;}"
        "[hidden]{display:none!important;}"
        ".row{display:flex;gap:10px;align-items:flex-start;margin-top:6px;}"
        ".row .hint{flex:1;margin:4px 0 0;}"
        ".row .btn{white-space:nowrap;padding:7px 10px;}"
        ".btn:disabled{opacity:.5;}"
        ".ck{display:flex;align-items:center;gap:8px;cursor:pointer;padding:4px 0;}"
        ".ck input{width:18px;height:18px;margin:0;}"
        ".hint{font-size:12px;color:#9ca3af;margin:6px 0 0;}"
        ".warn{color:#fbbf24;}"
        ".why{background:#7f1d1d;color:#fff;border-radius:4px;padding:10px 12px;"
             "font-size:14px;line-height:1.4;margin-bottom:12px;}"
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
        "<h1>&#127760; OG Bridge</h1>"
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
          "<div id='why' class='why' hidden></div>"
          "<form action='/save' method='post' onsubmit='return check()'>"
            "<label for='net'>WiFi network</label>"
            "<select id='net' onchange='pick()'><option value=''>Searching&hellip;</option></select>"
            "<div class='row'>"
              "<p id='nh' class='hint'></p>"
              "<button type='button' class='btn sml' id='sc' onclick='load(1)'>Search again</button>"
            "</div>"
            "<input type='hidden' name='ssid' id='ssid'>"
            "<div id='pw'>"
              "<label for='pass'>WiFi password</label>"
              "<input type='password' name='pass' id='pass' maxlength='64'"
                     " autocapitalize='none' autocorrect='off' spellcheck='false'>"
              "<label class='ck'><input type='checkbox' id='show' onchange='"
                "document.getElementById(\"pass\").type=this.checked?\"text\":\"password\"'>"
                " Show password</label>"
            "</div>"
            "<div id='peer'>"
              "<label for='pip'>IP address of the other box</label>"
              "<input type='text' name='peer_ip' id='pip' maxlength='15' inputmode='decimal'"
                     " value='%s' placeholder='192.168.1.x'>"
              "<p class='hint'>Both boxes need the address of the other one. "
                "You can enter it later, once both are in your WiFi.</p>"
            "</div>"
            "<label class='ck'><input type='checkbox' id='adv' onchange='pick()'>"
              " Advanced settings</label>"
            "<div id='av' hidden>"
              "<label for='man'>WiFi name (SSID) by hand, for a hidden network</label>"
              "<input type='text' id='man' maxlength='32' oninput='pick()'"
                     " autocapitalize='none' autocorrect='off' spellcheck='false'"
                     " placeholder='Leave blank to use the list above'>"
            "</div>"
            "<p id='er' class='hint warn' role='alert'></p>"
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
            "<span><button class='btn sml' id='sv' onclick='save()'>Save as file</button> "
            "<button class='btn sml' onclick='clearTerm()'>Clear</button></span>"
          "</div>"
          "<div id='term'></div>"
          "<p class='hint'>For a question or a bug report: <b>Save as file</b> collects state and log. "
            "It holds no password, and the names of the WiFi networks are replaced.</p>"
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
            "<tr><td style='color:#9ca3af;padding:6px 0;vertical-align:top'>Radio board</td>"
                "<td>%s</td></tr>"
          "</table>"
          "<p class='hint warn'>%s</p>"
          "<hr style='border-color:#374151;margin:14px 0'>"
          "<p style='font-size:13px;color:#9ca3af;margin-bottom:10px'>"
            "Upload a new <code style='color:#a3e635'>ogbridge.bin</code> to update the device over WiFi. "
            "The radio board gets its part after the restart."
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
                "<td style='padding:7px 0'>AP setup mode &ndash; connect to <code style='color:#a3e635'>ogbridge-XXXXXX</code></td>"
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
                "<td style='padding:7px 0'><span class='sw blf' style='background:#ef4444'></span></td>"
                "<td style='padding:7px 0;color:#9ca3af'>Fast blink &bull; 4&thinsp;Hz</td>"
                "<td style='padding:7px 0'>The radio board does not answer &ndash; the line at the top tells what to check</td>"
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
            "off=+r.headers.get('X-Log-Next');"
            "if(!txt.length){dot(0);return;}"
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
          "x.open('POST','/ota');x.setRequestHeader('X-OGBridge','ota');"
          "x.upload.onprogress=function(e){m.textContent=Math.round(100*e.loaded/e.total)+' %%';};"
          "x.onload=function(){m.textContent=x.responseText;b.disabled=false;};"
          "x.onerror=function(){m.textContent='Connection lost, try again';b.disabled=false;};"
          "x.send(f);"
        "}"
        "function clearTerm(){document.getElementById('term').textContent='';}"
        /* ── Logging: everything for a bug report in one file ── */
        "async function get(u){"
          "try{var r=await fetch(u,{cache:'no-store'});"
            "if(r.ok)return [await r.text(),+r.headers.get('X-Log-Next')];}catch(e){}"
          "return ['(no answer)',0];"
        "}"
        "async function save(){"
          "var b=$('sv'),t='OG Bridge, '+new Date().toISOString()+'\\n',w=[],o=0,i,s;b.disabled=true;"
          "for(s of ['/ota','/status','/link','/radio'])t+='\\n== '+s+'\\n'+(await get(s))[0]+'\\n';"
          "t+='\\n== /logs\\n';"
          "for(i=0;i<8;i++){s=await get('/logs?from='+o);t+=s[0];o=s[1];if(!s[0]||!o)break;}"
          "try{var n=JSON.parse((await get('/networks'))[0]);"
            "w=[n.saved].concat(n.nets.map(function(x){return x.s;}));}catch(e){}"
          /* Names of networks that only the log still knows */
          "t.replace(/ auth \\d+  '(.*)'$|Connecting to '(.*)' \\(max/gm,function(a,x,y){w.push(x||y);});"
          "w.filter(function(x,j){return x&&w.indexOf(x)==j;})"
            ".sort(function(x,y){return y.length-x.length;})"
            ".forEach(function(x,j){var q=x.length<3?\"'\":'';"
              "t=t.split(q+x+q).join(q+'[WiFi '+(j+1)+']'+q);});"
          "var a=document.createElement('a');"
          "a.href=URL.createObjectURL(new Blob([t],{type:'text/plain'}));"
          "a.download='ogbridge-log.txt';a.click();b.disabled=false;"
        "}"
        /* ── Setup: networks ── */
        "var $=function(i){return document.getElementById(i);},N={nets:[],saved:''};"
        "function sig(d){return d>=-65?'good':d>=-75?'ok':d>=-84?'weak':'too weak';}"
        "function opt(v,t,off){var o=document.createElement('option');"
          "o.value=v;o.textContent=t;o.disabled=!!off;$('net').appendChild(o);}"
        "function why(){"
          "var n='\"'+N.saved+'\"',s=' ('+N.fail_dbm+' dBm)',"
          "go=' Unplug the box and plug it in closer to the router or a repeater.',"
          "t={weak_accepted:'The password is right, but the signal of '+n+' is too weak'+s+'.'+go+"
              "' You do not have to enter anything again.',"
            "weak:'The signal of '+n+' is too weak'+s+' to log in.'+go,"
            "password:n+' refused the login. Please check the password.',"
            "not_found:n+' was not found. The box needs a 2.4 GHz network.',"
            "no_address:'The password is right, but '+n+' gave the box no IP address. Restart the router or check its DHCP.',"
            "other:'No connection to '+n+' (reason '+N.reason+').'}[N.fail];"
          "$('why').hidden=!t;$('why').textContent=t?'Last try: '+t:'';"
        "}"
        "function fill(){"
          "var c=$('net').value||N.saved,seen=0;$('net').textContent='';"
          "opt('',N.nets.length?'Choose your WiFi':'No network found');"
          "N.nets.forEach(function(n){if(n.s==N.saved)seen=1;"
            "opt(n.s,n.s+' – '+(n.a==2?'not supported':sig(n.d))+' ('+n.d+' dBm)',n.a==2);});"
          "if(N.saved&&!seen)opt(N.saved,N.saved+' – '+(N.now?sig(N.now)+' ('+N.now+' dBm)':'saved, not found now'));"
          "$('net').value=c;if($('net').selectedIndex<0)$('net').value='';"
          "why();pick();"
        "}"
        "function cur(){"
          "var m=$('adv').checked?$('man').value:'',v=m||$('net').value,"
              "n=m?null:N.nets.filter(function(x){return x.s==v;})[0];"
          "return {s:v,hand:!!m,n:n,keep:!!v&&v==N.saved&&N.has_pass};"
        "}"
        "function pick(){"
          "var c=cur(),n=c.n,w=n&&n.d<-75&&!($('why').textContent&&c.s==N.saved);"
          "$('av').hidden=!$('adv').checked;$('er').textContent='';"
          "$('pw').hidden=!!n&&n.a==0;"
          "$('pass').placeholder=c.keep?'Leave blank to keep the saved one':c.hand?'Leave blank for an open network':'';"
          "$('nh').className='hint'+(w?' warn':'');"
          "$('nh').textContent=w?'Very little signal here. Put the box closer to the router or a repeater, or it will lose the connection.':"
            "n&&n.a==0?'This network is open, it has no password.':'Only 2.4 GHz networks are shown.';"
        "}"
        "function check(){"
          "var c=cur(),p=$('pass').value,e='';"
          "if(!c.s)e='Choose your WiFi first.';"
          "else if(new TextEncoder().encode(c.s).length>32)e='This name is too long.';"
          "else if(c.n&&c.n.a==0)$('pass').value='';"
          "else if(p?p.length<8:!c.keep&&!c.hand)e=p?'A WiFi password has at least 8 characters.':'Enter the WiFi password.';"
          "$('er').textContent=e;$('ssid').value=c.s;return !e;"
        "}"
        "async function load(again){"
          "var b=$('sc');b.disabled=true;b.textContent='Searching…';"
          "for(var i=0;i<8;i++){"
            "try{var r=await fetch('/networks',{method:again?'POST':'GET',cache:'no-store'});"
              "if(r.ok){N=await r.json();break;}}catch(e){}"
            "again=0;"                          /* the phone may lose us while the box searches */
            "await new Promise(function(f){setTimeout(f,1500);});"
          "}"
          "if(N.setup)$('av').appendChild($('peer'));"
          "fill();b.disabled=false;b.textContent='Search again';"
        "}"
        "load(0);"
        "async function setDbg(en){"
          "await fetch('/debug?en='+(en?'1':'0'),{method:'POST'});"
        "}"
        "</script></body></html>";

    size_t buf_size = sizeof(html_fmt) + sizeof(my_ip) + 2 * sizeof(peer_ip) + 512;
    char *page = malloc(buf_size);
    if (!page) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    snprintf(page, buf_size, html_fmt,
             my_ip,
             peer_ip[0] ? peer_ip : "not set",
             peer_ip,
             esp_app_get_description()->version,
             esp_app_get_elf_sha256_str(),
             esp_get_idf_version(),
             radio_board_text()[0] ? radio_board_text() : "no answer yet",
             radio_board_hint() ? radio_board_hint() : "");

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_send(req, page, HTTPD_RESP_USE_STRLEN);
    free(page);
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/*  /networks  – what the setup page needs to know                      */
/* ------------------------------------------------------------------ */
static esp_err_t get_networks(httpd_req_t *req)
{
    char    line[260], name[200], ssid[33] = "";
    size_t  pass_len = 0;
    int8_t  dbm;
    uint8_t reason;

    nvs_handle_t h;
    if (nvs_open("zb_cfg", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(ssid);
        nvs_get_str(h, "wifi_ssid", ssid, &len);
        if (nvs_get_str(h, "wifi_pass", NULL, &pass_len) != ESP_OK) pass_len = 0;
        nvs_close(h);
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");

    const wifi_net_t *nets;
    int               count = wifi_get_networks(&nets);
    wifi_fail_t       fail  = wifi_get_failure(&dbm, &reason);

    json_string(name, sizeof(name), ssid);
    snprintf(line, sizeof(line), "{\"saved\":%s,", name);
    httpd_resp_sendstr_chunk(req, line);
    snprintf(line, sizeof(line),
             "\"has_pass\":%s,\"setup\":%s,\"now\":%d,"
             "\"fail\":\"%s\",\"fail_dbm\":%d,\"reason\":%u,\"nets\":[",
             pass_len > 1 ? "true" : "false",        /* the length counts the final 0 */
             wifi_get_app_mode() == WIFI_APP_MODE_SETUP ? "true" : "false",
             wifi_get_rssi(), wifi_fail_name(fail), dbm, reason);
    httpd_resp_sendstr_chunk(req, line);
    for (int i = 0; i < count; i++) {
        json_string(name, sizeof(name), nets[i].ssid);
        snprintf(line, sizeof(line), "%s{\"s\":%s,\"d\":%d,\"a\":%u}",
                 i ? "," : "", name, nets[i].dbm, nets[i].lock);
        httpd_resp_sendstr_chunk(req, line);
    }
    httpd_resp_sendstr_chunk(req, "]}");
    return httpd_resp_sendstr_chunk(req, NULL);
}

static esp_err_t post_networks(httpd_req_t *req)
{
    wifi_scan_networks();                   /* if it fails, the old list stays */
    return get_networks(req);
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
    char   body[384] = { 0 };       /* 32 + 64 characters, each up to 3 in the form */
    size_t n         = 0;
    if (req->content_len == 0 || req->content_len >= sizeof(body)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Empty or too long");
        return ESP_FAIL;
    }
    while (n < req->content_len) {
        int got = httpd_req_recv(req, body + n, req->content_len - n);
        if (got <= 0) return ESP_FAIL;
        n += (size_t)got;
    }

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
    char   old_ssid[33] = "";
    size_t old_len      = sizeof(old_ssid);
    nvs_get_str(nvs_h, "wifi_ssid", old_ssid, &old_len);
    nvs_set_str(nvs_h, "wifi_ssid", ssid);
    /* Blank keeps the password, but not that of another network */
    if (strlen(pass) > 0 || strcmp(ssid, old_ssid) != 0)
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
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "</head><body>"
        "<h2>&#10003; Saved – rebooting&hellip;</h2>"
        "<p>The box now connects to your WiFi, its LED blinks yellow.</p>"
        "<p><b>Red or green:</b> it worked.</p>"
        "<p><b>Blue again after a minute:</b> it did not. Connect to the WiFi "
        "ogbridge-&hellip; again and open 192.168.4.1, the reason is at the top.</p>"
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
    size_t n = log_sink_read(&from, buf, LOG_CHUNK_MAX);
    char   next[12];
    snprintf(next, sizeof(next), "%u", (unsigned)from);
    httpd_resp_set_hdr(req, "X-Log-Next", next);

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
    char line[280];
    zigbee_status_t  zb;
    zb_vlink_stats_t vs;
    uint16_t         peer = 0xFFFE;
    bool             peer_known = zb_vlink_get_peer(&peer);
    zb_vlink_get_stats(&vs);

    int n;
    const char *problem = radio_board_problem();
    if (problem) {
        n = snprintf(line, sizeof(line), "No Zigbee: %s", problem);
    } else if (!zigbee_get_status(&zb)) {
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
    httpd_uri_t u_icon  = { .uri = "/favicon.svg", .method = HTTP_GET, .handler = get_favicon };
    httpd_uri_t u_nets  = { .uri = "/networks", .method = HTTP_GET,  .handler = get_networks  };
    httpd_uri_t u_scan  = { .uri = "/networks", .method = HTTP_POST, .handler = post_networks };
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
    httpd_register_uri_handler(server, &u_icon);
    httpd_register_uri_handler(server, &u_nets);
    httpd_register_uri_handler(server, &u_scan);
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
