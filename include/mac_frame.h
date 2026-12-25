// Copyright (c) 2026 OldGuyDevelopment

#pragma once

/**
 * mac_frame  –  minimal IEEE 802.15.4-2003/2006 MAC header parser
 *
 * Shared by the virtual link (which frame goes where) and the radio
 * diagnostics (who sent what).  2015 frames (version 2) are not handled.
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* ezb_radio_frame_t.length is the PHR value, it includes the 2-byte FCS */
#define FCS_LEN             2u

/* Frame control field */
#define FC_TYPE(fc)         ((fc) & 0x0007u)
#define FC_TYPE_DATA        0x0001u
#define FC_TYPE_CMD         0x0003u
#define FC_ACK_REQ          (1u << 5)
#define FC_PANID_COMP       (1u << 6)
#define FC_DST_MODE(fc)     (((fc) >> 10) & 0x3u)
#define FC_VERSION(fc)      (((fc) >> 12) & 0x3u)
#define FC_SRC_MODE(fc)     (((fc) >> 14) & 0x3u)
#define ADDR_NONE           0u
#define ADDR_SHORT          2u
#define ADDR_EXT            3u

typedef struct {
    uint16_t fc;
    uint8_t  seq;
    uint8_t  hdr_len;          /* offset of the MAC payload */
    uint8_t  dst_mode;
    uint16_t dst_pan;
    uint16_t dst_short;
    uint8_t  dst_ext[8];
    uint8_t  src_mode;
    uint16_t src_short;
    uint8_t  src_ext[8];
} mac_hdr_t;

/** len is the PSDU length without FCS. */
static inline bool mac_parse(const uint8_t *p, uint8_t len, mac_hdr_t *h)
{
    if (len < 3) return false;
    memset(h, 0, sizeof(*h));
    h->fc       = (uint16_t)(p[0] | (p[1] << 8));
    h->seq      = p[2];
    h->dst_mode = FC_DST_MODE(h->fc);
    h->src_mode = FC_SRC_MODE(h->fc);
    if (FC_VERSION(h->fc) >= 2) return false;
    if (h->dst_mode == 1 || h->src_mode == 1) return false;   /* reserved */

    uint8_t off = 3;
    if (h->dst_mode != ADDR_NONE) {
        if (off + 2 > len) return false;
        h->dst_pan = (uint16_t)(p[off] | (p[off + 1] << 8));
        off += 2;
        if (h->dst_mode == ADDR_SHORT) {
            if (off + 2 > len) return false;
            h->dst_short = (uint16_t)(p[off] | (p[off + 1] << 8));
            off += 2;
        } else {
            if (off + 8 > len) return false;
            memcpy(h->dst_ext, &p[off], 8);
            off += 8;
        }
    }
    if (h->src_mode != ADDR_NONE) {
        if (!(h->fc & FC_PANID_COMP) || h->dst_mode == ADDR_NONE) {
            off += 2;                                   /* source PAN ID */
        }
        if (h->src_mode == ADDR_SHORT) {
            if (off + 2 > len) return false;
            h->src_short = (uint16_t)(p[off] | (p[off + 1] << 8));
            off += 2;
        } else {
            if (off + 8 > len) return false;
            memcpy(h->src_ext, &p[off], 8);
            off += 8;
        }
    }
    h->hdr_len = off;
    return true;
}
