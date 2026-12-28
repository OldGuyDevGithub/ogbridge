// Copyright (c) 2026 OldGuyDevelopment

/**
 * wifi_setup.h
 *
 * The parts of the WiFi setup that need no hardware: list of networks for the
 * setup page, why a connection failed, reading the form.  Tested on the PC by
 * tools/test_wifi_setup.c.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_NETS_MAX   20
#define WIFI_WEAK_DBM   (-76)   /* from here down a connection does not last */

typedef enum {
    WIFI_LOCK_OPEN        = 0,
    WIFI_LOCK_PASSWORD    = 1,
    WIFI_LOCK_UNSUPPORTED = 2,  /* WEP, WPA1 only, networks with user names */
} wifi_lock_t;

typedef struct {
    char    ssid[33];
    int8_t  dbm;
    uint8_t lock;               /* wifi_lock_t */
} wifi_net_t;

typedef enum {
    WIFI_FAIL_NONE = 0,
    WIFI_FAIL_NOT_FOUND,
    WIFI_FAIL_WEAK,             /* too weak to even check the password */
    WIFI_FAIL_WEAK_ACCEPTED,    /* password right, too weak to stay */
    WIFI_FAIL_PASSWORD,
    WIFI_FAIL_NO_ADDRESS,       /* password right, no answer from DHCP */
    WIFI_FAIL_OTHER,
} wifi_fail_t;

/** Adds one access point.  A name appears once, with its strongest signal; strongest first. */
void wifi_list_add(wifi_net_t *list, int *count, const char *ssid, int8_t dbm, wifi_lock_t lock);

/** Entry with this name or NULL. */
const wifi_net_t *wifi_list_find(const wifi_net_t *list, int count, const char *ssid);

/**
 * Why the connection failed.
 * @param accepted  the access point let us in, only the address was missing
 * @param refused   it turned us away while checking the password
 * @param dbm       signal of the network, 0 = not seen
 */
wifi_fail_t wifi_fail_reason(bool accepted, bool refused, int8_t dbm);

/** Short name for the log and the setup page. */
const char *wifi_fail_name(wifi_fail_t fail);

/** Writes a JSON string with quotes.  Returns false if it did not fit. */
bool json_string(char *dst, size_t size, const char *src);

/** Reads one field of a URL-encoded form.  Empty if it is missing. */
void form_get(const char *body, const char *key, char *value, size_t size);

#ifdef __cplusplus
}
#endif
