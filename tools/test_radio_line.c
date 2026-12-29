// Copyright (c) 2026 OldGuyDevelopment
//
// Test of main/radio_line.c on the PC:
//   gcc -Wall -Wextra -Werror -fsanitize=address,undefined -Iinclude tools/test_radio_line.c main/radio_line.c -o t && ./t

#include "radio_line.h"
#include <stdio.h>
#include <string.h>

static int s_bad, s_all;
#define OK(x) do { s_all++; if (!(x)) { s_bad++; printf("line %d: %s\n", __LINE__, #x); } } while (0)

/* Written a second time on purpose, so one mistake does not hide in both */
static uint16_t crc(const uint8_t *p, size_t n)
{
    uint16_t c = 0xFFFF;
    while (n--) {
        uint16_t t = (uint16_t)((c ^ *p++) & 0xFF);
        for (int i = 0; i < 8; i++) t = (t & 1) ? (uint16_t)((t >> 1) ^ 0x8408) : (uint16_t)(t >> 1);
        c = (uint16_t)((c >> 8) ^ t);
    }
    return c;
}

static size_t frame(uint8_t *out, const uint8_t *p, size_t n)
{
    uint8_t  raw[600];
    uint16_t c = (uint16_t)~crc(p, n);
    memcpy(raw, p, n);
    raw[n] = (uint8_t)c;
    raw[n + 1] = (uint8_t)(c >> 8);
    size_t k = 0;
    out[k++] = 0x7E;
    for (size_t i = 0; i < n + 2; i++) {
        if (raw[i] == 0x7E || raw[i] == 0x7D || raw[i] == 0x11 || raw[i] == 0x13 || raw[i] == 0xF8) {
            out[k++] = 0x7D;
            out[k++] = raw[i] ^ 0x20;
        } else {
            out[k++] = raw[i];
        }
    }
    out[k++] = 0x7E;
    return k;
}

static size_t answer(uint8_t *out, const char *text)
{
    uint8_t p[300] = { 0x81, 0x06, 0x02 };
    size_t  n = strlen(text) + 1;
    memcpy(p + 3, text, n);
    return frame(out, p, n + 3);
}

static uint8_t s_in[RADIO_ANSWER_MAX];

static int feed(radio_reader_t *r, const uint8_t *p, size_t n, char *text, size_t size)
{
    int hits = 0;
    for (size_t i = 0; i < n; i++) {
        size_t len = radio_frame_byte(r, p[i]);
        hits += len && radio_answer(r->buf, len, text, size);
    }
    return hits;
}

static uint32_t rnd(void)
{
    static uint32_t x = 1;
    x = x * 1664525u + 1013904223u;
    return x >> 8;
}

/* ------------------------------------------------------------------ */
static void test_version(void)
{
    uint8_t q[RADIO_QUESTION_MAX], w[RADIO_QUESTION_MAX * 2];
    size_t  n = radio_question(q);
    static const uint8_t ask[] = { 0x81, 0x02, 0x02 };
    OK(n <= RADIO_QUESTION_MAX && n == frame(w, ask, 3) && !memcmp(q, w, n));

    uint8_t f[900];
    char    text[RADIO_TEXT_MAX];
    radio_reader_t r = { .buf = s_in, .size = sizeof(s_in) };
    const char *v = "OPENTHREAD/9cb1c1d3; esp32c6; 2026-12-29";
    n = answer(f, v);
    OK(feed(&r, f, n, text, sizeof(text)) == 1 && !strcmp(text, v));

    /* Other messages, noise and half a frame before it */
    static const uint8_t reset[] = { 0x80, 0x06, 0x00, 0x72 };
    static const uint8_t noise[] = { 0x00, 0xFF, 0x7D, 0x7E, 0x81, 0x06, 0x02, 'x' };
    size_t k = frame(f, reset, sizeof(reset));
    memcpy(f + k, noise, sizeof(noise));
    k += sizeof(noise);
    k += answer(f + k, "}~\x11\x13 radio");             /* escaped and not printable */
    r = (radio_reader_t){ .buf = s_in, .size = sizeof(s_in) };
    OK(feed(&r, f, k, text, sizeof(text)) == 1 && !strcmp(text, "}~?? radio"));

    /* Wrong CRC, wrong transaction, empty text */
    n = answer(f, v);
    f[9] ^= 1;
    OK(feed(&r, f, n, text, sizeof(text)) == 0);
    uint8_t other[] = { 0x82, 0x06, 0x02, 'a', 0 };
    n = frame(f, other, sizeof(other));
    OK(feed(&r, f, n, text, sizeof(text)) == 0);
    n = answer(f, "");
    OK(feed(&r, f, n, text, sizeof(text)) == 0);

    /* Longest text, then one that does not fit, then a good one again */
    char big[260];
    memset(big, 'a', sizeof(big));
    big[RADIO_TEXT_MAX - 1] = 0;
    n = answer(f, big);
    OK(feed(&r, f, n, text, sizeof(text)) == 1 && !strcmp(text, big));
    char tiny[8];
    OK(feed(&r, f, n, tiny, sizeof(tiny)) == 1 && !strcmp(tiny, "aaaaaaa"));
    big[RADIO_TEXT_MAX - 1] = 'a';
    big[250] = 0;
    n = answer(f, big);
    OK(feed(&r, f, n, text, sizeof(text)) == 0);
    n = answer(f, v);
    OK(feed(&r, f, n, text, sizeof(text)) == 1 && !strcmp(text, v));

    /* Endless garbage must not write outside */
    for (int i = 0; i < 300000; i++) radio_frame_byte(&r, (uint8_t)rnd());
    n = answer(f, v);
    OK(feed(&r, f, n, text, sizeof(text)) == 1 && !strcmp(text, v));

    /* Which build is it? */
    char     chip[12], version[32];
    uint32_t id = 0;
    OK(radio_answer_build("esp32c6 0.10.4 1a2b3c4d, up 14 s, last start: power on", chip, version, &id) &&
       !strcmp(chip, "esp32c6") && !strcmp(version, "0.10.4") && id == 0x1a2b3c4d);
    OK(radio_answer_build("esp32h2 1.0.0 00000001, up", chip, version, &id) && !strcmp(chip, "esp32h2") && id == 1);
    OK(!radio_answer_build("esp32c6 0.10.3, up 14 s, last start: power on", chip, version, &id));
    OK(!radio_answer_build("openthread-esp32/4de1eeb-005c5cefc; esp32h2;  2026-12-29 10:00:47 UTC", chip, version, &id));
    OK(!radio_answer_build("", chip, version, &id));
}

/* ------------------------------------------------------------------ */
/*  Update over a line that loses and changes bytes                     */
/* ------------------------------------------------------------------ */
#define FLASH_MAX 300000
static uint8_t        s_flash[FLASH_MAX], s_image[FLASH_MAX];
static size_t         s_written, s_begins, s_finishes, s_image_size, s_fail_at;
static bool           s_check_ok, s_knows, s_in_update;
static unsigned       s_bad_per_million, s_chatter;
static radio_receiver_t s_radio;
static radio_reader_t   s_radio_reader;
static uint8_t        s_radio_buf[RADIO_UPDATE_FRAME_MAX], s_back[200000];
static size_t         s_back_in, s_back_out, s_last_done;
static int            s_unplug_after = -1;

static bool fl_begin(size_t size) { s_begins++; s_written = 0; return size <= FLASH_MAX; }
static bool fl_write(const uint8_t *p, size_t n)
{
    if (s_fail_at && s_written >= s_fail_at) return false;
    memcpy(s_flash + s_written, p, n);
    s_written += n;
    return true;
}
static bool fl_finish(void) { s_finishes++; return s_check_ok && !memcmp(s_flash, s_image, s_written); }
static const radio_flash_t s_fl = { fl_begin, fl_write, fl_finish };

static bool spoil(uint8_t *b)
{
    if (rnd() % 1000000 >= s_bad_per_million) return false;
    if (rnd() & 1) return true;                         /* lost */
    *b ^= (uint8_t)(1u << (rnd() % 8));
    return false;
}

static void back(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n && s_back_in < sizeof(s_back); i++) {
        uint8_t b = p[i];
        if (!spoil(&b)) s_back[s_back_in++] = b;
    }
}

static void w_write(void *ctx, const uint8_t *p, size_t n)
{
    (void)ctx;
    if (s_unplug_after >= 0 && s_unplug_after-- == 0) s_knows = false;
    if (s_back_out == s_back_in) s_back_out = s_back_in = 0;
    for (unsigned i = 0; i < s_chatter; i++) {          /* the running radio reports a frame */
        uint8_t p2[40] = { 0x80, 0x06, 0x71 }, f[100];
        for (int k = 3; k < 40; k++) p2[k] = (uint8_t)rnd();
        if (!s_in_update) back(f, frame(f, p2, sizeof(p2)));
    }
    for (size_t i = 0; i < n; i++) {
        uint8_t b = p[i], out[RADIO_UPDATE_REPLY_MAX];
        if (spoil(&b)) continue;
        size_t len = radio_frame_byte(&s_radio_reader, b);
        if (!len || !s_knows) continue;
        if (!s_in_update && !radio_update_wanted(s_radio_buf, len)) continue;
        s_in_update = true;
        size_t k = radio_update_take(&s_radio, s_radio_buf, len, out);
        OK(k <= sizeof(out));
        back(out, k);
    }
}
static int w_read(void *ctx, int ms) { (void)ctx; (void)ms; return s_back_out < s_back_in ? s_back[s_back_out++] : -1; }
static void w_progress(void *ctx, size_t done, size_t size) { (void)ctx; s_all++; if (done > size || done < s_last_done) s_bad++; s_last_done = done; }

static radio_update_result_t update(size_t size, unsigned bad)
{
    static const radio_wire_t wire = { w_write, w_read, w_progress, NULL };
    for (size_t i = 0; i < size; i++) s_image[i] = i % 7 ? (uint8_t)rnd() : 0x7E;       /* many to escape */
    s_image_size = size;
    s_bad_per_million = bad;
    s_radio = (radio_receiver_t){ .flash = &s_fl };
    s_radio_reader = (radio_reader_t){ .buf = s_radio_buf, .size = sizeof(s_radio_buf), .only = RADIO_UPDATE_HEAD };
    s_in_update = false;
    s_begins = s_finishes = s_written = s_back_in = s_back_out = s_last_done = 0;
    return radio_update_send(&wire, s_image, size);
}
static bool arrived(void) { return s_radio.done && s_written == s_image_size && !memcmp(s_flash, s_image, s_image_size); }

static void test_update(void)
{
    s_knows = s_check_ok = true;
    static const size_t sizes[] = { 1, 511, 512, 513, 1024, 225104 };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        OK(update(sizes[i], 0) == RADIO_UPDATE_SENT && arrived() && s_begins == 1 && s_finishes == 1);
    }
    s_chatter = 30;                                     /* the radio was still working */
    OK(update(5000, 0) == RADIO_UPDATE_SENT && arrived());

    /* Disturbed line: arrives whole or not at all, never damaged */
    int good = 0;
    for (int i = 0; i < 40; i++) {
        radio_update_result_t res = update(60000, 200);
        good += res == RADIO_UPDATE_SENT;
        OK(res == RADIO_UPDATE_SENT ? arrived() : !s_radio.done || arrived());
        OK(s_begins <= 1 && s_finishes <= 1);
    }
    OK(good >= 38);
    for (int i = 0; i < 40; i++) {
        update(20000, 3000);                            /* hopeless */
        OK(!s_radio.done || arrived());
    }

    /* Everything that can go wrong */
    s_knows = false;
    OK(update(5000, 0) == RADIO_UPDATE_NO_REPLY && s_begins == 0);
    s_knows = true;
    OK(update(FLASH_MAX - 1, 0) == RADIO_UPDATE_SENT);
    s_fail_at = 2048;
    OK(update(5000, 0) == RADIO_UPDATE_REFUSED && !s_radio.done);
    s_fail_at = 0;
    s_check_ok = false;
    OK(update(5000, 0) == RADIO_UPDATE_REFUSED && !s_radio.done);
    s_check_ok = true;
    s_unplug_after = 5;
    OK(update(5000, 0) == RADIO_UPDATE_BROKEN_OFF && !s_radio.done);
    s_unplug_after = -1;
    s_knows = true;

    /* Frames of the update must not disturb an older radio: no Spinel header, and the other way round */
    uint8_t spinel[] = { 0x81, 0x02, 0x02 }, out[RADIO_UPDATE_REPLY_MAX];
    radio_receiver_t r = { .flash = &s_fl };
    OK(!(RADIO_UPDATE_HEAD & 0x80) && !radio_update_wanted(spinel, 3) && radio_update_take(&r, spinel, 3, out) == 0);
    uint8_t early[] = { RADIO_UPDATE_HEAD, 'D', 0, 0, 0, 0, 1, 2 }, huge[] = { RADIO_UPDATE_HEAD, 'D', 0, 0, 0, 0, 1, 2 };
    s_written = 0;
    OK(radio_update_take(&r, early, 8, out) && s_written == 0);
    uint8_t begin[] = { RADIO_UPDATE_HEAD, 'B', 1, 0, 0, 0 };
    OK(radio_update_take(&r, begin, 6, out) && radio_update_take(&r, huge, 8, out) && s_written == 0);   /* more than announced */
}

int main(void)
{
    static const uint8_t check[] = "123456789";
    OK((uint16_t)~crc(check, 9) == 0x906E);             /* known value of CRC-16/X-25 */
    test_version();
    test_update();
    printf("%d checks, %d failed\n", s_all, s_bad);
    return s_bad != 0;
}
