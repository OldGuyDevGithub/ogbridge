// Copyright (c) 2026 OldGuyDevelopment

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * radio_line  –  what the two boards say to each other before the Zigbee stack starts
 *
 *  - The main C6 asks the radio board for its version.  The stack would end in
 *    a crash without an answer.
 *  - The main C6 sends the radio board a new firmware.
 *
 * The same file is part of both firmwares.  Plain C without ESP-IDF, tested on
 * the PC by tools/test_radio_line.c.
 */

/* ------------------------------------------------------------------ */
/*  Frames: Spinel over HDLC, as spoken by Espressif's ot_rcp           */
/* ------------------------------------------------------------------ */
#define RADIO_FRAME_MAX(len)  (2 * ((len) + 2) + 2)     /* every byte escaped, CRC, flags */

typedef struct {
    uint8_t *buf;           /* room for a whole frame with its CRC */
    size_t   size;
    size_t   len;
    uint8_t  only;          /* 0: all frames, else only those that begin with this byte */
    bool     escaped;
    bool     skip;
} radio_reader_t;

/** Writes `head` and `data` as one frame, returns its length. */
size_t radio_frame_write(uint8_t *out, const uint8_t *head, size_t head_len,
                         const uint8_t *data, size_t len);

/** Takes one received byte.  Returns the length of a complete frame without its
 *  CRC, it stays in buf until the next byte.  0: nothing complete or damaged. */
size_t radio_frame_byte(radio_reader_t *r, uint8_t byte);

/* ------------------------------------------------------------------ */
/*  Version                                                             */
/* ------------------------------------------------------------------ */
#define RADIO_TEXT_MAX      128     /* the stack reads no more than that either */
#define RADIO_QUESTION_MAX  RADIO_FRAME_MAX(3)
#define RADIO_ANSWER_MAX    (3 + RADIO_TEXT_MAX + 2)

/** Writes the question, returns its length. */
size_t radio_question(uint8_t out[RADIO_QUESTION_MAX]);

/** true: the frame is the answer, `text` now holds it, printable characters only. */
bool radio_answer(const uint8_t *frame, size_t len, char *text, size_t size);

/** Our radio firmware since 0.10.4 answers "esp32c6 0.10.4 1a2b3c4d, up ...":
 *  chip, version and the start of the SHA-256 of its build.  Else false. */
bool radio_answer_build(const char *text, char chip[12], char version[32], uint32_t *build);

/* ------------------------------------------------------------------ */
/*  New firmware for the radio board                                    */
/* ------------------------------------------------------------------ */
/* First byte of the frames.  Spinel frames begin with 0x80 or more, so ot_rcp
 * and older radio firmware drop ours. */
#define RADIO_UPDATE_HEAD       0x4F
#define RADIO_UPDATE_BLOCK      512
#define RADIO_UPDATE_FRAME_MAX  (6 + RADIO_UPDATE_BLOCK + 2)
#define RADIO_UPDATE_REPLY_MAX  RADIO_FRAME_MAX(7)

typedef struct {
    void (*write)(void *ctx, const uint8_t *data, size_t len);
    int  (*read)(void *ctx, int wait_ms);           /* one byte, -1: none came in that time */
    void (*progress)(void *ctx, size_t done, size_t size);
    void  *ctx;
} radio_wire_t;

typedef enum {
    RADIO_UPDATE_SENT,          /* complete and checked, the radio board restarts with it */
    RADIO_UPDATE_NO_REPLY,      /* its firmware does not know updates yet */
    RADIO_UPDATE_REFUSED,
    RADIO_UPDATE_BROKEN_OFF,
} radio_update_result_t;

/** Main C6: sends the firmware and waits for the check at the other end. */
radio_update_result_t radio_update_send(const radio_wire_t *w, const uint8_t *image, size_t size);

typedef struct {
    bool (*begin)(size_t size);
    bool (*write)(const uint8_t *data, size_t len);
    bool (*finish)(void);                           /* check it and start it next time */
} radio_flash_t;

typedef struct {
    const radio_flash_t *flash;
    size_t               size, next;
    bool                 begun, done, failed;
} radio_receiver_t;

/** Does this frame ask for an update? */
bool radio_update_wanted(const uint8_t *frame, size_t len);

/** Radio board: takes one frame, returns the length of the reply in `out`. */
size_t radio_update_take(radio_receiver_t *r, const uint8_t *frame, size_t len,
                         uint8_t out[RADIO_UPDATE_REPLY_MAX]);
