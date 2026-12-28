// Copyright (c) 2026 OldGuyDevelopment

#include "wifi_setup.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void wifi_list_add(wifi_net_t *list, int *count, const char *ssid, int8_t dbm, wifi_lock_t lock)
{
    if (ssid[0] == '\0') return;                        /* hidden network */

    int i = 0;
    while (i < *count && strcmp(list[i].ssid, ssid) != 0) i++;
    if (i < *count) {
        if (dbm <= list[i].dbm) return;
    } else if (*count < WIFI_NETS_MAX) {
        (*count)++;
    } else if (dbm > list[--i].dbm) {
        /* full: takes the place of the weakest */
    } else {
        return;
    }
    for (; i > 0 && list[i - 1].dbm < dbm; i--) list[i] = list[i - 1];
    snprintf(list[i].ssid, sizeof(list[i].ssid), "%s", ssid);
    list[i].dbm  = dbm;
    list[i].lock = (uint8_t)lock;
}

const wifi_net_t *wifi_list_find(const wifi_net_t *list, int count, const char *ssid)
{
    for (int i = 0; i < count; i++)
        if (strcmp(list[i].ssid, ssid) == 0) return &list[i];
    return NULL;
}

wifi_fail_t wifi_fail_reason(bool accepted, bool refused, int8_t dbm)
{
    bool weak = dbm != 0 && dbm <= WIFI_WEAK_DBM;
    if (accepted) return weak ? WIFI_FAIL_WEAK_ACCEPTED : WIFI_FAIL_NO_ADDRESS;
    if (weak)     return WIFI_FAIL_WEAK;
    if (refused)  return WIFI_FAIL_PASSWORD;
    return dbm == 0 ? WIFI_FAIL_NOT_FOUND : WIFI_FAIL_OTHER;
}

const char *wifi_fail_name(wifi_fail_t fail)
{
    static const char *const names[] = {
        "", "not_found", "weak", "weak_accepted", "password", "no_address", "other",
    };
    return (size_t)fail < sizeof(names) / sizeof(names[0]) ? names[fail] : "other";
}

bool json_string(char *dst, size_t size, const char *src)
{
    size_t n = 0;
    if (size < 3) return false;
    dst[n++] = '"';
    for (; *src; src++) {
        unsigned char c = (unsigned char)*src;
        if (n + 8 > size) { dst[0] = '\0'; return false; }      /* longest: \u00XX + quote + end */
        if (c == '"' || c == '\\') { dst[n++] = '\\'; dst[n++] = (char)c; }
        else if (c < 0x20)         n += (size_t)snprintf(dst + n, size - n, "\\u%04x", c);
        else                       dst[n++] = (char)c;
    }
    dst[n++] = '"';
    dst[n]   = '\0';
    return true;
}

void form_get(const char *body, const char *key, char *value, size_t size)
{
    size_t klen = strlen(key), n = 0;
    value[0] = '\0';
    while (strncmp(body, key, klen) != 0 || body[klen] != '=') {
        body = strchr(body, '&');
        if (!body) return;
        body++;
    }
    for (const char *s = body + klen + 1; *s && *s != '&' && n < size - 1; n++) {
        if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char hex[3] = { s[1], s[2], '\0' };
            value[n] = (char)strtol(hex, NULL, 16);
            s += 3;
        } else {
            value[n] = *s == '+' ? ' ' : *s;
            s++;
        }
    }
    value[n] = '\0';
}
