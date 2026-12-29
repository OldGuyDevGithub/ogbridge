// Copyright (c) 2026 OldGuyDevelopment

#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Name of the NVS partition that holds the Zigbee datasets (partitions.csv). */
#define ZIGBEE_STORAGE_PARTITION "zb_nvs"

typedef struct {
    bool     joined;
    uint16_t short_addr;
    uint8_t  ext_addr[8];   /**< little-endian, as on air */
    uint16_t pan_id;
    uint8_t  channel;
    bool     identifying;   /* "Identify" was pressed and still runs */
} zigbee_status_t;

/** Initialise the Zigbee router and start the stack task. */
void zigbee_init(void);

/** false while the stack starts, and as long as the radio board is missing. */
bool zigbee_is_running(void);

/** Takes the lock of the stack, release it with esp_zigbee_lock_release().
 *  false: the stack does not run (yet).  Asking it for anything would crash. */
bool zigbee_lock(void);

/** Button action, safe from any task:
 *  not joined -> start network steering (join),
 *  joined     -> open the network for joining for 180 s. */
void zigbee_join_network(void);

/** Wipe the stored Zigbee network.  Does not return if the stack is
 *  running (the stack restarts the chip). */
void zigbee_factory_reset(void);

/** Snapshot of the current network state.  Safe from any task.
 *  Returns false if the stack is not running or busy. */
bool zigbee_get_status(zigbee_status_t *st);

/** Ask the coordinator for a sign of life, through the mesh and the tunnel.
 *  Returns the time in ms, or -1 without an answer.  Blocks up to 15 s; call
 *  from one task only, with 8 KB of stack or more. */
int zigbee_ping_coordinator(void);

#ifdef __cplusplus
}
#endif
