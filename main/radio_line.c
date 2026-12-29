// Copyright (c) 2026 OldGuyDevelopment

/**
 * radio_line.c  –  see radio_line.h
 *
 * Every frame stands between two flags and ends with a CRC-16/X-25, low byte first.
 */

#include "radio_line.h"
#include <stdio.h>

#define FLAG            0x7E
#define ESCAPE          0x7D
#define CRC_START       0xFFFF
#define CRC_GOOD        0xF0B8      /* over data and CRC */

static uint16_t crc_add(uint16_t crc, uint8_t byte)
{
    crc ^= byte;
    for (int i = 0; i < 8; i++) crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0x8408) : (uint16_t)(crc >> 1);
    return crc;
}

static size_t put(uint8_t *out, size_t n, uint8_t byte)
{
    if (byte == FLAG || byte == ESCAPE || byte == 0x11 || byte == 0x13 || byte == 0xF8) {
        out[n++] = ESCAPE;
        byte ^= 0x20;
    }
    out[n++] = byte;
    return n;
}

size_t radio_frame_write(uint8_t *out, const uint8_t *head, size_t head_len,
                         const uint8_t *data, size_t len)
{
    uint16_t crc = CRC_START;
    size_t   n   = 0;
    out[n++] = FLAG;
    for (size_t i = 0; i < head_len + len; i++) {
        uint8_t byte = i < head_len ? head[i] : data[i - head_len];
        n   = put(out, n, byte);
        crc = crc_add(crc, byte);
    }
    crc ^= 0xFFFF;
    n = put(out, n, (uint8_t)crc);
    n = put(out, n, (uint8_t)(crc >> 8));
    out[n++] = FLAG;
    return n;
}

size_t radio_frame_byte(radio_reader_t *r, uint8_t byte)
{
    if (byte == FLAG) {
        size_t len = r->skip || r->len < 3 ? 0 : r->len;
        r->len     = 0;
        r->escaped = r->skip = false;
        uint16_t crc = CRC_START;
        for (size_t i = 0; i < len; i++) crc = crc_add(crc, r->buf[i]);
        return len && crc == CRC_GOOD ? len - 2 : 0;
    }
    if (r->skip) return 0;
    if (byte == ESCAPE) {
        r->escaped = true;
        return 0;
    }
    if (r->escaped) {
        byte ^= 0x20;
        r->escaped = false;
    }
    if (r->len == r->size || (r->len == 0 && r->only && byte != r->only)) r->skip = true;
    else r->buf[r->len++] = byte;
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Version                                                             */
/* ------------------------------------------------------------------ */
#define SPINEL_HEADER   0x81        /* interface 0, transaction 1 */
#define CMD_GET         0x02
#define CMD_IS          0x06
#define PROP_VERSION    0x02

size_t radio_question(uint8_t out[RADIO_QUESTION_MAX])
{
    static const uint8_t ask[] = { SPINEL_HEADER, CMD_GET, PROP_VERSION };
    return radio_frame_write(out, ask, sizeof(ask), NULL, 0);
}

bool radio_answer(const uint8_t *frame, size_t len, char *text, size_t size)
{
    if (len < 4 || size == 0 || frame[0] != SPINEL_HEADER || frame[1] != CMD_IS ||
        frame[2] != PROP_VERSION) return false;

    size_t n = 0;
    for (size_t i = 3; i < len && frame[i] && n + 1 < size; i++) {
        text[n++] = frame[i] >= 0x20 && frame[i] < 0x7F ? (char)frame[i] : '?';
    }
    text[n] = '\0';
    return n > 0;
}

bool radio_answer_build(const char *text, char chip[12], char version[32], uint32_t *build)
{
    unsigned int id  = 0;
    int          end = 0;
    if (sscanf(text, "%11s %31s %8x%n", chip, version, &id, &end) != 3 || text[end] != ',') return false;
    *build = id;
    return true;
}

/* ------------------------------------------------------------------ */
/*  New firmware for the radio board                                    */
/*                                                                      */
/*  Main C6:  head, 'B', size            begin                          */
/*            head, 'D', offset, bytes   one block                      */
/*            head, 'E', size            end: check, restart            */
/*  Radio:    head, 'A', next, status    how far it is, 0 = good        */
/*  One block at a time: nothing may arrive while the radio board writes */
/*  to its flash.                                                       */
/* ------------------------------------------------------------------ */
#define BEGIN_TRIES     3
#define BEGIN_WAIT_MS   300
#define BLOCK_TRIES     8
#define BLOCK_WAIT_MS   500         /* erasing a sector takes 400 ms at worst */
#define END_TRIES       2
#define END_WAIT_MS     4000        /* reads and checks everything */

static size_t message(uint8_t *out, char type, size_t value, const uint8_t *data, size_t len)
{
    const uint8_t head[6] = { RADIO_UPDATE_HEAD, (uint8_t)type, (uint8_t)value, (uint8_t)(value >> 8),
                              (uint8_t)(value >> 16), (uint8_t)(value >> 24) };
    return radio_frame_write(out, head, sizeof(head), data, len);
}

static size_t value_of(const uint8_t *frame)
{
    return (size_t)(frame[2] | (uint32_t)frame[3] << 8 | (uint32_t)frame[4] << 16 | (uint32_t)frame[5] << 24);
}

/* 1: the radio board is at `next`, 0: no reply, -1: it refuses */
static int send(const radio_wire_t *w, char type, size_t value, const uint8_t *data, size_t len,
                size_t next, int tries, int wait_ms)
{
    uint8_t        out[RADIO_FRAME_MAX(6 + RADIO_UPDATE_BLOCK)], in[16];
    size_t         n = message(out, type, value, data, len);
    radio_reader_t r = { .buf = in, .size = sizeof(in), .only = RADIO_UPDATE_HEAD };

    while (tries--) {
        w->write(w->ctx, out, n);
        /* Frames of the running radio may come in between, but not for ever */
        for (int byte, count = 0; count < 4096 && (byte = w->read(w->ctx, wait_ms)) >= 0; count++) {
            if (radio_frame_byte(&r, (uint8_t)byte) != 7 || in[1] != 'A') continue;
            if (in[6]) return -1;
            if (value_of(in) == next) return 1;         /* else late, for an earlier block */
        }
    }
    return 0;
}

radio_update_result_t radio_update_send(const radio_wire_t *w, const uint8_t *image, size_t size)
{
    int ok = send(w, 'B', size, NULL, 0, 0, BEGIN_TRIES, BEGIN_WAIT_MS);
    if (ok == 0) return RADIO_UPDATE_NO_REPLY;

    for (size_t at = 0, len; ok > 0 && at < size; at += len) {
        len = size - at < RADIO_UPDATE_BLOCK ? size - at : RADIO_UPDATE_BLOCK;
        ok  = send(w, 'D', at, image + at, len, at + len, BLOCK_TRIES, BLOCK_WAIT_MS);
        if (w->progress) w->progress(w->ctx, at + len, size);
    }
    /* size + 1 = checked.  Without that reply the next question for the version tells. */
    if (ok > 0) ok = send(w, 'E', size, NULL, 0, size + 1, END_TRIES, END_WAIT_MS);
    return ok > 0 ? RADIO_UPDATE_SENT : ok < 0 ? RADIO_UPDATE_REFUSED : RADIO_UPDATE_BROKEN_OFF;
}

bool radio_update_wanted(const uint8_t *frame, size_t len)
{
    return len == 6 && frame[0] == RADIO_UPDATE_HEAD && frame[1] == 'B';
}

size_t radio_update_take(radio_receiver_t *r, const uint8_t *frame, size_t len,
                         uint8_t out[RADIO_UPDATE_REPLY_MAX])
{
    if (len < 6 || frame[0] != RADIO_UPDATE_HEAD) return 0;
    size_t value = value_of(frame), bytes = len - 6;

    switch (frame[1]) {
    case 'B':
        if (r->begun) break;                            /* repeated */
        r->size   = value;
        r->begun  = true;
        r->failed = !r->flash->begin(value);
        break;
    case 'D':
        if (!r->begun || r->failed || value != r->next || bytes == 0 || bytes > r->size - r->next) break;
        r->failed = !r->flash->write(frame + 6, bytes);
        if (!r->failed) r->next += bytes;
        break;
    case 'E':
        if (!r->begun || r->failed || r->done) break;
        r->failed = value != r->size || r->next != r->size || !r->flash->finish();
        r->done   = !r->failed;
        break;
    default:
        return 0;
    }
    uint8_t status = r->begun && !r->failed ? 0 : 1;
    return message(out, 'A', r->next + r->done, &status, 1);
}
