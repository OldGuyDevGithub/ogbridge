// Copyright (c) 2026 OldGuyDevelopment
//
// Test of main/wifi_setup.c on the PC:
//   gcc -Wall -Wextra -Werror -fsanitize=address,undefined -Iinclude tools/test_wifi_setup.c main/wifi_setup.c -o t && ./t

#include "wifi_setup.h"
#include <stdio.h>
#include <string.h>

static int s_bad, s_all;
#define OK(x) do { s_all++; if (!(x)) { s_bad++; printf("line %d: %s\n", __LINE__, #x); } } while (0)

static void test_list(void)
{
    wifi_net_t l[WIFI_NETS_MAX];
    int n = 0;
    wifi_list_add(l, &n, "Home", -91, WIFI_LOCK_PASSWORD);
    wifi_list_add(l, &n, "", -20, WIFI_LOCK_OPEN);              /* hidden */
    wifi_list_add(l, &n, "Guest", -70, WIFI_LOCK_OPEN);
    OK(n == 2 && !strcmp(l[0].ssid, "Guest"));
    wifi_list_add(l, &n, "Home", -58, WIFI_LOCK_PASSWORD);      /* repeater of the same network */
    wifi_list_add(l, &n, "Home", -80, WIFI_LOCK_PASSWORD);
    OK(n == 2 && !strcmp(l[0].ssid, "Home") && l[0].dbm == -58 && !strcmp(l[1].ssid, "Guest"));
    OK(wifi_list_find(l, n, "Guest") == &l[1] && !wifi_list_find(l, n, "guest"));

    char name[16];
    for (int i = 0; i < 40; i++) { snprintf(name, sizeof(name), "n%d", i); wifi_list_add(l, &n, name, (int8_t)(-99 + i), WIFI_LOCK_PASSWORD); }
    OK(n == WIFI_NETS_MAX && !strcmp(l[0].ssid, "Home") && !strcmp(l[1].ssid, "n39"));
    for (int i = 1; i < n; i++) OK(l[i - 1].dbm >= l[i].dbm);
    for (int i = 0; i < n; i++) for (int k = i + 1; k < n; k++) OK(strcmp(l[i].ssid, l[k].ssid));

    n = 0;
    wifi_list_add(l, &n, "12345678901234567890123456789012", -50, WIFI_LOCK_PASSWORD);
    OK(strlen(l[0].ssid) == 32);
}

static void test_reason(void)
{
    OK(wifi_fail_reason(true,  false, -91) == WIFI_FAIL_WEAK_ACCEPTED);   /* seen on 2026-12-28 */
    OK(wifi_fail_reason(true,  true,  -91) == WIFI_FAIL_WEAK_ACCEPTED);
    OK(wifi_fail_reason(true,  false, -60) == WIFI_FAIL_NO_ADDRESS);
    OK(wifi_fail_reason(false, true,  -60) == WIFI_FAIL_PASSWORD);
    OK(wifi_fail_reason(false, true,  0)   == WIFI_FAIL_PASSWORD);
    OK(wifi_fail_reason(false, true,  -88) == WIFI_FAIL_WEAK);
    OK(wifi_fail_reason(false, false, 0)   == WIFI_FAIL_NOT_FOUND);
    OK(wifi_fail_reason(false, false, -60) == WIFI_FAIL_OTHER);
    OK(!strcmp(wifi_fail_name(WIFI_FAIL_NONE), "") && !strcmp(wifi_fail_name(WIFI_FAIL_OTHER), "other"));
    OK(!strcmp(wifi_fail_name(WIFI_FAIL_WEAK_ACCEPTED), "weak_accepted"));
}

static void test_json(void)
{
    char b[200], tiny[10];
    OK(json_string(b, sizeof(b), "Ben's \"WLAN\" \\ <b>") && !strcmp(b, "\"Ben's \\\"WLAN\\\" \\\\ <b>\""));
    OK(json_string(b, sizeof(b), "a\x01\nz") && !strcmp(b, "\"a\\u0001\\u000az\""));
    OK(json_string(b, sizeof(b), "Müller") && !strcmp(b, "\"Müller\""));
    OK(json_string(b, sizeof(b), "") && !strcmp(b, "\"\""));
    char worst[33]; memset(worst, 1, 32); worst[32] = 0;
    OK(json_string(b, sizeof(b), worst) && strlen(b) == 32 * 6 + 2);
    OK(!json_string(tiny, sizeof(tiny), "too long for it") && !tiny[0]);
}

static void test_form(void)
{
    char v[33], p[65];
    const char *f = "ssid=Caf%C3%A9+%26+Bar%3D1&pass=a%2Bb%25c&peer_ip=";
    form_get(f, "ssid", v, sizeof(v));    OK(!strcmp(v, "Café & Bar=1"));
    form_get(f, "pass", p, sizeof(p));    OK(!strcmp(p, "a+b%c"));
    form_get(f, "peer_ip", v, sizeof(v)); OK(!strcmp(v, ""));
    form_get(f, "nothing", v, sizeof(v)); OK(!strcmp(v, ""));
    form_get("xpass=1&pass=2", "pass", v, sizeof(v)); OK(!strcmp(v, "2"));
    form_get("pass=%zz%4", "pass", v, sizeof(v));     OK(!strcmp(v, "%zz%4"));

    /* 32 bytes that are 96 characters in the form used to be cut */
    char body[128] = "ssid="; for (int i = 0; i < 16; i++) strcat(body, "%C3%BC");
    form_get(body, "ssid", v, sizeof(v)); OK(strlen(v) == 32 && !strncmp(v + 30, "ü", 2));
    form_get("ssid=123456789", "ssid", v, 5); OK(!strcmp(v, "1234"));
}

int main(void)
{
    test_list(); test_reason(); test_json(); test_form();
    printf("%d of %d right\n", s_all - s_bad, s_all);
    return s_bad != 0;
}
