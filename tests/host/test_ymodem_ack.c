/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Host-side unit test of when ymodem_receive() drops what is queued around an
 * ACK. A sender that answers at once, as one on a fast link does, must not
 * have its next packet thrown away by the drain that goes with the ACK, and
 * a duplicate of the packet being ACKed must be thrown away and not answered.
 * An end of batch sent again by an earlier transfer is ACKed. Also how long
 * it waits for the next thing from a sender that is gone: the end of the
 * batch, or the first data packet after a header.
 */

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

#define ACK 0x06
#define NAK 0x15
#define EOT 0x04

static uint8_t q[4096]; /* what the sender has put on the line */
static size_t q_len, q_pos;
static int phase, acks;
static char got[16];
static size_t got_len;
static int vanish;               /* the sender is gone after the end of file */
static unsigned crc_reqs;        /* the 'C's the receiver has sent */
static unsigned crc_reqs_at_eof; /* and how many there were at the end of file */
static int vanish_hdr;           /* the sender is gone after its header is ACKed */
static unsigned crc_reqs_at_hdr; /* the 'C's there were when the header was ACKed */
static int stale;                /* an end of batch is sent first, as by the sender of a
                                    transfer before, whose last ACK was lost */
static unsigned stale_acks;      /* the ACKs of that */

static void enq(const void *p, size_t n)
{
    memcpy(q + q_len, p, n);
    q_len += n;
}

/* A 128 byte packet: SOH, seq, ~seq, data, CRC. */
static void enq_pkt(uint8_t seq, const void *data, size_t n, uint8_t pad)
{
    uint8_t pkt[3 + 128 + 2];
    uint16_t crc;

    memset(pkt + 3, pad, 128);
    memcpy(pkt + 3, data, n);
    pkt[0] = 0x01;
    pkt[1] = seq;
    pkt[2] = (uint8_t)~seq;
    crc = ymodem_crc16(pkt + 3, 128);
    pkt[131] = (uint8_t)(crc >> 8);
    pkt[132] = (uint8_t)crc;
    enq(pkt, sizeof(pkt));
}

static int io_read(void *ctx, uint8_t *buf, size_t len, unsigned timeout_ms)
{
    size_t n = q_len - q_pos;

    (void)ctx;
    (void)timeout_ms;
    if (n > len) {
        n = len;
    }
    memcpy(buf, q + q_pos, n);
    q_pos += n;
    return (int)n;
}

/*
 * The sender, which answers the moment it is written to: the header on the
 * first 'C', and then each packet on the ACK of the one before. It sends no
 * 'C' of its own and does not resend: a packet that is lost is lost. The data
 * packet is sent twice, as by a sender that timed out and sent it again.
 */
static int io_write(void *ctx, const uint8_t *buf, size_t len)
{
    (void)ctx;
    for (size_t i = 0; i < len; i++) {
        switch (buf[i]) {
        case 'C':
            crc_reqs++;
            if (phase == 0 && stale == 1) {
                enq_pkt(0, "", 0, 0);
                phase = 6;
            } else if (phase == 0) {
                enq_pkt(0,
                        "fw\0"
                        "5",
                        4, 0);
                phase = 1;
            }
            break;
        case ACK:
            acks++;
            if (phase == 6) { /* the stale end of batch: now the real session */
                stale_acks++;
                stale = 2;
                phase = 0;
            } else if (phase == 1) { /* the header: the data, and again */
                crc_reqs_at_hdr = crc_reqs;
                if (!vanish_hdr) {
                    enq_pkt(1, "hello", 5, 0x1a);
                    enq_pkt(1, "hello", 5, 0x1a);
                }
                phase = 2;
            } else if (phase == 2) { /* the data: end of file */
                uint8_t eot = EOT;
                enq(&eot, 1);
                phase = 3;
            } else if (phase == 4) { /* the end of file: end of batch */
                crc_reqs_at_eof = crc_reqs;
                if (!vanish) {
                    enq_pkt(0, "", 0, 0);
                }
                phase = 5;
            }
            break;
        case NAK:
            if (phase == 3) { /* the first EOT is NAKed, so sent again */
                uint8_t eot = EOT;
                enq(&eot, 1);
                phase = 4;
            }
            break;
        }
    }
    return 0;
}

static int rx_open(void *ctx, const char *name, long size)
{
    (void)ctx;
    (void)name;
    (void)size;
    return 0;
}

static int rx_write(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    if (got_len + len < sizeof(got)) {
        memcpy(got + got_len, data, len);
        got_len += len;
    }
    return 0;
}

static void rx_close(void *ctx, int ok)
{
    (void)ctx;
    (void)ok;
}

static void reset(void)
{
    q_len = q_pos = 0;
    phase = acks = 0;
    got_len = 0;
    crc_reqs = crc_reqs_at_eof = crc_reqs_at_hdr = 0;
    vanish = vanish_hdr = 0;
    stale = 0;
    stale_acks = 0;
}

int main(void)
{
    ymodem_io_t io = { NULL, io_read, io_write };
    ymodem_rx_t rx = { NULL, rx_open, rx_write, rx_close };
    ymodem_opts_t opts = { .timeout_ms = 1, .retries = 3, .start_retries = 3 };
    int rc = ymodem_receive(&io, &rx, &opts);

    CHECK(rc == YMODEM_OK);
    CHECK(got_len == 5 && memcmp(got, "hello", 5) == 0);
    /* The header, the data once, the end of file and the end of batch. */
    CHECK(acks == 4);

    /*
     * A sender that is gone after the end of file. The receiver waits as long
     * as it is told for a sender to start, but for the end of the batch only
     * for the retries of a packet: it has the file, and it was not told that
     * there is more.
     */
    reset();
    vanish = 1;
    opts.start_retries = 100000;
    rc = ymodem_receive(&io, &rx, &opts);
    CHECK(rc == YMODEM_ERR_TIMEOUT);
    CHECK(got_len == 5 && memcmp(got, "hello", 5) == 0);
    CHECK(crc_reqs - crc_reqs_at_eof <= opts.retries);

    /*
     * And one that is gone after its header is ACKed: no file arrives, and
     * the receiver gives up after the retries of a packet, as for the end of
     * the batch, and not after the start budget.
     */
    reset();
    vanish_hdr = 1;
    rc = ymodem_receive(&io, &rx, &opts);
    CHECK(rc == YMODEM_ERR_TIMEOUT);
    CHECK(got_len == 0);
    CHECK(crc_reqs - crc_reqs_at_hdr <= opts.retries);

    /*
     * A sender that is asking again for the ACK of its end of batch, from a
     * transfer that has been left. It is ACKed, so that it finishes, and the
     * file that is sent after it is still received.
     */
    reset();
    stale = 1;
    opts.flags = YMODEM_OPT_ACK_STALE_END;
    rc = ymodem_receive(&io, &rx, &opts);
    CHECK(rc == YMODEM_OK);
    CHECK(stale_acks == 1);
    CHECK(got_len == 5 && memcmp(got, "hello", 5) == 0);

    /* By default it is an empty batch, and that is the end of the transfer. */
    reset();
    stale = 1;
    opts.flags = 0;
    rc = ymodem_receive(&io, &rx, &opts);
    CHECK(rc == YMODEM_OK);
    CHECK(got_len == 0);

    if (failures) {
        fprintf(stderr, "%d failures (rc %d, %d ACKs)\n", failures, rc, acks);
        return 1;
    }
    printf("ymodem ack: ok\n");
    return 0;
}
