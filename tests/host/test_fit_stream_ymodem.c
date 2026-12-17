/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 *
 * Host-side tests of a FIT received through the real YMODEM receiver into
 * fit_stream, as HILT does over the UART. The sender is a script of packets,
 * with duplicates, corruption and early ends in it. fit_stream relies on the
 * receiver calling write once for each good packet, in order, and never for a
 * duplicate, and these check that it does.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libfdt.h>

#include "image/fit_stream.h"
#include <crc32.h>
#include <ymodem.h>

#define SOH 1
#define STX 2
#define EOT 4
#define CAN 0x18

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

/* ---- fake target memory ---- */

#define MEM_BASE 0x20140000u
#define MEM_SIZE 0x4000u
#define MEM_FILL 0xa5

static uint8_t memory[MEM_SIZE];

static bool range_ok(void *ctx, uint32_t addr, size_t size)
{
    (void)ctx;
    return addr >= MEM_BASE && size <= MEM_SIZE && addr - MEM_BASE <= MEM_SIZE - size;
}

static void *ptr(void *ctx, uint32_t addr)
{
    (void)ctx;
    if (addr < MEM_BASE || addr - MEM_BASE >= MEM_SIZE)
        return NULL;
    return memory + (addr - MEM_BASE);
}

static const struct fit_stream_mem mem_ops = { .range_ok = range_ok, .ptr = ptr };

/* ---- a FIT with two images ---- */

#define FW_SIZE 700u
/* The FIT is then 2 KB and a tail that fits a 128 byte packet, so that the
 * automatic choice of packet size sends 1K packets, and a small one last. */
#define EXTRA_SIZE 740u
#define FW_LOAD    MEM_BASE
#define EXTRA_LOAD (MEM_BASE + 0x1000)

static uint8_t fw_data[FW_SIZE];
static uint8_t extra_data[EXTRA_SIZE];
static _Alignas(8) uint8_t fit[0x2000];
static size_t fit_len;

static void add_image(void *fdt, const char *name, uint32_t load, uint32_t offset,
                      const uint8_t *data, uint32_t size)
{
    CHECK(fdt_begin_node(fdt, name) == 0);
    CHECK(fdt_property_string(fdt, "type", "firmware") == 0);
    CHECK(fdt_property_string(fdt, "arch", "riscv") == 0);
    CHECK(fdt_property_string(fdt, "compression", "none") == 0);
    CHECK(fdt_property_u32(fdt, "load", load) == 0);
    CHECK(fdt_property_u32(fdt, "entry", load) == 0);
    CHECK(fdt_property_u32(fdt, "data-offset", offset) == 0);
    CHECK(fdt_property_u32(fdt, "data-size", size) == 0);
    CHECK(fdt_begin_node(fdt, "hash-1") == 0);
    CHECK(fdt_property_string(fdt, "algo", "crc32") == 0);
    CHECK(fdt_property_u32(fdt, "value", crc32_calc(data, size)) == 0);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_end_node(fdt) == 0);
}

/* Build the FIT, with the extra image loading to extra_load. */
static void build_fit(uint32_t extra_load)
{
    void *fdt = fit;
    size_t fdt_len;

    for (size_t i = 0; i < FW_SIZE; i++)
        fw_data[i] = (uint8_t)(i * 7 + 1);
    for (size_t i = 0; i < EXTRA_SIZE; i++)
        extra_data[i] = (uint8_t)(i * 13 + 5);

    memset(fit, 0, sizeof(fit));
    CHECK(fdt_create(fdt, 0x800) == 0);
    CHECK(fdt_finish_reservemap(fdt) == 0);
    CHECK(fdt_begin_node(fdt, "") == 0);
    CHECK(fdt_begin_node(fdt, "images") == 0);
    add_image(fdt, "fw", FW_LOAD, 0, fw_data, FW_SIZE);
    add_image(fdt, "extra", extra_load, FW_SIZE, extra_data, EXTRA_SIZE);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_begin_node(fdt, "configurations") == 0);
    CHECK(fdt_property_string(fdt, "default", "conf") == 0);
    CHECK(fdt_begin_node(fdt, "conf") == 0);
    CHECK(fdt_property_string(fdt, "firmware", "fw") == 0);
    CHECK(fdt_property_string(fdt, "loadables", "extra") == 0);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_finish(fdt) == 0);

    fdt_len = (fdt_totalsize(fdt) + 3u) & ~3u;
    memcpy(fit + fdt_len, fw_data, FW_SIZE);
    memcpy(fit + fdt_len + FW_SIZE, extra_data, EXTRA_SIZE);
    fit_len = fdt_len + FW_SIZE + EXTRA_SIZE;
}

/* ---- scripted transport ---- */

static uint8_t in[0x4000];
static size_t in_len, in_pos;
static size_t gaps[64], ngaps, gap_i; /* offsets in `in` where a read times out once */

static unsigned sent_1k, sent_128; /* data packets in the script, by size */

static void script_reset(void)
{
    in_len = in_pos = ngaps = gap_i = 0;
    sent_1k = sent_128 = 0;
}

static void put(const void *p, size_t n)
{
    memcpy(in + in_len, p, n);
    in_len += n;
}

static void gap(void)
{
    gaps[ngaps++] = in_len;
}

/* The line is quiet for long enough that a drain takes it as finished. */
static void quiet(void)
{
    gap();
    gap();
}

static int t_read(void *c, uint8_t *buf, size_t len, unsigned ms)
{
    size_t avail = in_len - in_pos;

    (void)c;
    (void)ms;
    if (gap_i < ngaps && gaps[gap_i] == in_pos) {
        gap_i++;
        return 0;
    }
    if (gap_i < ngaps && gaps[gap_i] - in_pos < avail)
        avail = gaps[gap_i] - in_pos;
    if (!avail)
        return 0;
    if (len > avail)
        len = avail;
    memcpy(buf, in + in_pos, len);
    in_pos += len;
    return (int)len;
}

static unsigned acks; /* ACKs the receiver has sent */

static int t_write(void *c, const uint8_t *buf, size_t len)
{
    (void)c;
    for (size_t i = 0; i < len; i++)
        acks += buf[i] == 0x06;
    return 0;
}

/* Put one packet in the script, padded as a sender does. bad corrupts its CRC. */
static void pkt(uint8_t seq, const uint8_t *d, size_t dl, size_t bs, bool bad)
{
    uint8_t p[1100], pad[1024];
    uint16_t crc;

    memset(pad, 0x1a, sizeof(pad));
    memcpy(pad, d, dl);
    p[0] = bs == 1024 ? STX : SOH;
    if (seq) { /* not the header, nor the end of batch */
        if (bs == 1024)
            sent_1k++;
        else
            sent_128++;
    }
    p[1] = seq;
    p[2] = (uint8_t)~seq;
    memcpy(p + 3, pad, bs);
    crc = ymodem_crc16(pad, bs);
    p[3 + bs] = (uint8_t)(crc >> 8);
    p[4 + bs] = (uint8_t)crc ^ (bad ? 0x55 : 0);
    put(p, 5 + bs);
}

static void hdr(const char *name, long size)
{
    uint8_t d[128] = { 0 };

    if (name) {
        strcpy((char *)d, name);
        if (size >= 0)
            sprintf((char *)d + strlen(name) + 1, "%ld", size);
    }
    pkt(0, d, sizeof(d), 128, false);
}

/*
 * A real sender goes quiet after each EOT, waiting for the reply, and again
 * after the last one until the receiver asks for the next header.
 */
static void eots(void)
{
    uint8_t e = EOT;

    put(&e, 1);
    gap();
    put(&e, 1);
    gap();
    gap();
}

struct script_opts {
    size_t bs;     /* data packet size, 128 or 1024; 0 is 1024 with a small last one */
    long announce; /* size in the header; default the FIT's length */
    bool dup_all;  /* every data packet is sent twice, back to back */
    bool
        lost_ack; /* every data packet is sent again after a pause, as if its ACK was lost */
    unsigned bad;  /* corrupt this packet (1 is the first), then send it again */
    unsigned stop; /* send only this many data packets (0 for all of them) */
    bool no_size;  /* no size in the header */
};

static void make_script(const struct script_opts *o)
{
    size_t pos = 0;
    unsigned seq = 1;
    long announce = o->announce ? o->announce : (long)fit_len;

    script_reset();
    /*
     * The sender sends a packet and waits for the reply: the pause (gap) after
     * each is where the receiver finds nothing waiting. Only a packet sent
     * twice in a row is there to be found.
     */
    hdr("platform-fw.fit", o->no_size ? -1 : announce);
    gap();
    while (pos < fit_len && (!o->stop || seq <= o->stop)) {
        size_t left = fit_len - pos;
        size_t bs = o->bs ? o->bs : (left <= 128 ? 128 : 1024);
        size_t n = left < bs ? left : bs;

        if (seq == o->bad) {
            pkt((uint8_t)seq, fit + pos, n, bs, true);
            quiet();
        }
        pkt((uint8_t)seq, fit + pos, n, bs, false);
        if (o->dup_all)
            pkt((uint8_t)seq, fit + pos, n, bs, false);
        gap();
        if (o->lost_ack) {
            pkt((uint8_t)seq, fit + pos, n, bs, false);
            gap();
        }
        pos += n;
        seq++;
    }
    eots();
    hdr(NULL, 0);
}

/* ---- the receiver, with the glue HILT has around fit_stream ---- */

static struct fit_stream stream;
static _Alignas(8) uint8_t fdt_buf[0x1000];
static size_t written;
static unsigned writes;

static int c_open(void *c, const char *name, long size)
{
    (void)c;
    (void)name;
    written = 0;
    writes = 0;
    /* The size bounds the FIT, so it has to be known. */
    if (size < 0)
        return 1;
    fit_stream_init(&stream, "test", fdt_buf, sizeof(fdt_buf), (size_t)size, &mem_ops);
    return 0;
}

static int c_write(void *c, const uint8_t *d, size_t n)
{
    (void)c;
    written += n;
    writes++;
    return fit_stream_write(&stream, d, n);
}

static void c_close(void *c, int ok)
{
    (void)c;
    (void)ok;
}

/* Returns ymodem_receive()'s result. */
static int receive(void)
{
    ymodem_io_t io = { NULL, t_read, t_write };
    ymodem_rx_t rx = { NULL, c_open, c_write, c_close };
    ymodem_opts_t o = { 10, 10, 3, YMODEM_OPT_NO_EMPTY_FILES | YMODEM_OPT_SINGLE_FILE };

    memset(memory, MEM_FILL, sizeof(memory));
    memset(fdt_buf, 0, sizeof(fdt_buf));
    acks = 0;
    return ymodem_receive(&io, &rx, &o);
}

static bool memory_untouched(void)
{
    for (size_t i = 0; i < sizeof(memory); i++)
        if (memory[i] != MEM_FILL)
            return false;
    return true;
}

/* A transfer that has to succeed, whatever the script does on the way. */
static void expect_loaded(const char *what, const struct script_opts *o)
{
    uint32_t entry = 0;
    int rc;

    build_fit(EXTRA_LOAD);
    make_script(o);
    rc = receive();
    if (rc)
        fprintf(stderr, "%s: ymodem_receive returned %d\n", what, rc);
    CHECK(rc == YMODEM_OK);
    CHECK(fit_stream_finish(&stream, &entry) == 0);
    CHECK(entry == FW_LOAD);
    CHECK(written == fit_len); /* no byte twice, none missing */
    CHECK(memcmp(memory + (FW_LOAD - MEM_BASE), fw_data, FW_SIZE) == 0);
    CHECK(memcmp(memory + (EXTRA_LOAD - MEM_BASE), extra_data, EXTRA_SIZE) == 0);
}

static void test_good_transfers(void)
{
    expect_loaded("1K packets", &(struct script_opts){ .bs = 1024 });
    expect_loaded("128 byte packets", &(struct script_opts){ .bs = 128 });
    expect_loaded("1K and a small last packet", &(struct script_opts){ 0 });
    /* That one has to have sent both sizes, the last one 128 bytes. */
    CHECK(fit_len % 1024 >= 1 && fit_len % 1024 <= 128);
    CHECK(sent_1k == fit_len / 1024);
    CHECK(sent_128 == 1);
}

/* ACKs for a transfer of packets data packets: the header, each packet, the EOT and the end of the batch. */
#define ACKS(packets) (1u + (packets) + 1u + 1u)

static void test_duplicates(void)
{
    unsigned packets_1k = (unsigned)((fit_len + 1023) / 1024);
    unsigned packets_128 = (unsigned)((fit_len + 127) / 128);

    /*
     * A packet that is sent twice in a row is already queued when the first
     * is ACKed, and is thrown away: one ACK for it, and none that would be
     * taken for the ACK of the packet after it.
     */
    expect_loaded("duplicated 1K packets",
                  &(struct script_opts){ .bs = 1024, .dup_all = true });
    CHECK(acks == ACKS(packets_1k));
    expect_loaded("duplicated 128 byte packets",
                  &(struct script_opts){ .bs = 128, .dup_all = true });
    CHECK(acks == ACKS(packets_128));

    /* The reply was lost, so the sender sends the packet again, after a pause:
     * it is ACKed again, as the sender is waiting for that. */
    expect_loaded("repeated 1K packets",
                  &(struct script_opts){ .bs = 1024, .lost_ack = true });
    CHECK(acks == ACKS(2 * packets_1k));
    expect_loaded("repeated 128 byte packets",
                  &(struct script_opts){ .bs = 128, .lost_ack = true });
    CHECK(acks == ACKS(2 * packets_128));
}

static void test_retransmissions(void)
{
    /* A packet with a bad CRC is NAKed and sent again. */
    expect_loaded("bad first packet", &(struct script_opts){ .bs = 1024, .bad = 1 });
    expect_loaded("bad middle packet", &(struct script_opts){ .bs = 1024, .bad = 2 });
    expect_loaded("bad last packet", &(struct script_opts){ .bs = 1024, .bad = 3 });
    expect_loaded("bad 128 byte packet", &(struct script_opts){ .bs = 128, .bad = 9 });
}

static void test_failed_transfers(void)
{
    uint32_t entry = 0;

    /* The sender stops before the end of the FIT */
    build_fit(EXTRA_LOAD);
    make_script(&(struct script_opts){ .bs = 1024, .stop = 2 });
    CHECK(receive() == YMODEM_ERR_SHORT);
    CHECK(fit_stream_finish(&stream, &entry) == -EBADMSG);

    /* The sender says the FIT is shorter than it is */
    build_fit(EXTRA_LOAD);
    make_script(&(struct script_opts){ .bs = 1024, .announce = (long)fit_len - 600 });
    CHECK(receive() != YMODEM_OK);
    CHECK(fit_stream_finish(&stream, &entry) == -EBADMSG);

    /* No size is sent, so the FIT is refused before any of it is taken */
    build_fit(EXTRA_LOAD);
    make_script(&(struct script_opts){ .bs = 1024, .no_size = true });
    CHECK(receive() == YMODEM_ERR_CALLBACK);
    CHECK(writes == 0 && memory_untouched());

    /* The second image is damaged before it is sent, so every packet has a good CRC */
    build_fit(EXTRA_LOAD);
    fit[fit_len - 10] ^= 0x40;
    make_script(&(struct script_opts){ .bs = 1024 });
    /* The hashes are not checked while the packets are ACKed, so it all arrives */
    CHECK(receive() == YMODEM_OK);
    CHECK(memcmp(memory + (FW_LOAD - MEM_BASE), fw_data, FW_SIZE) ==
          0); /* the first was fine */
    /* and the damage is found when the stream is finished */
    CHECK(fit_stream_finish(&stream, &entry) == -EBADMSG);

    /* An image that is not to be loaded where it says is stopped at the FDT */
    build_fit(MEM_BASE + MEM_SIZE); /* past the end of memory */
    make_script(&(struct script_opts){ .bs = 1024 });
    CHECK(receive() == YMODEM_ERR_CALLBACK);
    CHECK(memory_untouched());

    /* Not a FIT */
    build_fit(EXTRA_LOAD);
    memset(fit, 0x5a, 64);
    make_script(&(struct script_opts){ .bs = 1024 });
    CHECK(receive() == YMODEM_ERR_CALLBACK);
    CHECK(memory_untouched());
}

int main(void)
{
    test_good_transfers();
    test_duplicates();
    test_retransmissions();
    test_failed_transfers();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("all fit stream ymodem tests passed");
    return 0;
}
