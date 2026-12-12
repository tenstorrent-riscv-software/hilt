/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Host-side unit test of the size ymodem_receive() takes from the header
 * block: the digits are read within the block, whatever the sender left after
 * them. Meant to be run under ASan too, for a block that is all digits.
 */

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <ymodem.h>

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

static uint8_t wire[3 + 1024 + 2];
static size_t wire_len, wire_pos;
static long seen_size;
static int opened;

/* The sender: one header block, then silence. */
static int io_read(void *ctx, uint8_t *buf, size_t len, unsigned timeout_ms)
{
    size_t n = wire_len - wire_pos;

    (void)ctx;
    (void)timeout_ms;
    if (n > len) {
        n = len;
    }
    memcpy(buf, wire + wire_pos, n);
    wire_pos += n;
    return (int)n;
}

static int io_write(void *ctx, const uint8_t *buf, size_t len)
{
    (void)ctx;
    (void)buf;
    (void)len;
    return 0;
}

/* Take the size and refuse, which is all that is wanted of the header. */
static int rx_open(void *ctx, const char *name, long size)
{
    (void)ctx;
    (void)name;
    seen_size = size;
    opened = 1;
    return 1;
}

static int rx_write(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
    return 0;
}

static void rx_close(void *ctx, int ok)
{
    (void)ctx;
    (void)ok;
}

/* Send block 0 of n bytes made of body, zero padded, and return the size. */
static int header(size_t n, const void *body, size_t body_len, long *size)
{
    uint8_t *data = wire + 3;
    ymodem_io_t io = { NULL, io_read, io_write };
    ymodem_rx_t rx = { NULL, rx_open, rx_write, rx_close };
    ymodem_opts_t opts = { .timeout_ms = 1, .retries = 1, .start_retries = 1 };
    uint16_t crc;

    memset(data, 0, n);
    memcpy(data, body, body_len);
    wire[0] = n == 128 ? 0x01 : 0x02;
    wire[1] = 0;
    wire[2] = 0xff;
    crc = ymodem_crc16(data, n);
    wire[3 + n] = (uint8_t)(crc >> 8);
    wire[3 + n + 1] = (uint8_t)crc;
    wire_len = 3 + n + 2;
    wire_pos = 0;
    opened = 0;
    seen_size = 12345;

    (void)ymodem_receive(&io, &rx, &opts);
    *size = seen_size;
    return opened;
}

/* A header block of n bytes starting with a string literal, NULs and all. */
#define HEADER(n, lit, size) header(n, lit, sizeof(lit) - 1, size)

int main(void)
{
    uint8_t body[1024];
    long size;

    /* The usual header: name, size and the other fields. */
    CHECK(HEADER(128,
                 "fw.bin\0"
                 "12345 1700000000 0644\0",
                 &size));
    CHECK(size == 12345);

    /* A size of 0, and a name with no size at all. */
    CHECK(HEADER(128,
                 "fw.bin\0"
                 "0\0",
                 &size));
    CHECK(size == 0);
    CHECK(HEADER(128, "fw.bin\0", &size));
    CHECK(size == -1);

    /* Not digits, or something other than a digit first. */
    CHECK(HEADER(128,
                 "fw.bin\0"
                 "-5\0",
                 &size));
    CHECK(size == -1);
    CHECK(HEADER(128,
                 "fw.bin\0"
                 " 7\0",
                 &size));
    CHECK(size == -1);

    /* Digits that stop at a space, or end the block with no terminator. */
    CHECK(HEADER(128,
                 "fw.bin\0"
                 "99 7",
                 &size));
    CHECK(size == 99);
    memset(body, 0, sizeof(body));
    memcpy(body, "a", 2);
    memset(body + 2, '1', 126);
    CHECK(header(128, body, 128, &size));
    CHECK(size == LONG_MAX);

    /*
     * The same in a 1024 byte block. The digits run to the last byte, so
     * anything that reads for a terminator reads past the end of the receive
     * buffer, which ASan reports.
     */
    memset(body, '7', sizeof(body));
    body[0] = 'a';
    body[1] = 0;
    CHECK(header(1024, body, 1024, &size));
    CHECK(size == LONG_MAX);

    /* The largest size, and one more. */
    {
        char text[64];

        snprintf(text + 2, sizeof(text) - 2, "%ld", LONG_MAX);
        text[0] = 'a';
        text[1] = 0;
        CHECK(header(128, text, 2 + strlen(text + 2) + 1, &size));
        CHECK(size == LONG_MAX);
        memcpy(text + 2, "99999999999999999999", 21);
        CHECK(header(128, text, 2 + 21, &size));
        CHECK(size == LONG_MAX);
    }

    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    printf("ymodem header: ok\n");
    return 0;
}
