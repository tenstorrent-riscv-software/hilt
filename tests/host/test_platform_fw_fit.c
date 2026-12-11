/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Host-side test of the placeholder platform-fw FITs: the one for the silicon
 * and the one for the tt-atlantis QEMU, each built from its own DTS. They are
 * streamed through fit_stream as the UART boot receives them, into a model of
 * the memory the SRAM stage may load to, and have to load with their hashes
 * good, with cpl-fw where its DTS says. QEMU does not model the CPL SRAM, so its
 * FIT has to load without it, and the silicon FIT must not.
 *
 * Usage: test_platform_fw_fit silicon.fit qemu.fit cplfw_data.bin
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "image/fit_stream.h"
#include "image/load_window.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

/* The memory of the SRAM stage that a platform-fw FIT may load to */
#define SRAM_BASE 0x20140000u
#define SRAM_SIZE 0xbf000u /* up to 0x201ff000 */
#define CPL_BASE  0xa2140000u
#define CPL_SIZE  0x10000u

/* Where the DTS files put the images */
#define RUNTIME_LOAD     0x20150000u
#define CPL_LOAD_SILICON CPL_BASE
#define CPL_LOAD_QEMU    0x20180000u

static uint8_t sram[SRAM_SIZE];
static uint8_t cpl[CPL_SIZE];

/* What a machine can be loaded to: its windows, and whether the CPL SRAM exists */
struct machine {
    const struct load_window *windows;
    size_t nwindows;
    bool has_cpl;
};

static const struct load_window silicon_windows[] = {
    { SRAM_BASE, SRAM_SIZE },
    { CPL_BASE, CPL_SIZE },
};
static const struct load_window qemu_windows[] = {
    { SRAM_BASE, SRAM_SIZE },
};

static const struct machine silicon = { silicon_windows, 2, true };
static const struct machine qemu = { qemu_windows, 1, false };

static bool range_ok(void *ctx, uint32_t addr, size_t size)
{
    const struct machine *m = ctx;

    return load_windows_ok(m->windows, m->nwindows, addr, size);
}

static void *ptr(void *ctx, uint32_t addr)
{
    const struct machine *m = ctx;

    if (addr >= SRAM_BASE && addr - SRAM_BASE < SRAM_SIZE) {
        return sram + (addr - SRAM_BASE);
    }
    if (m->has_cpl && addr >= CPL_BASE && addr - CPL_BASE < CPL_SIZE) {
        return cpl + (addr - CPL_BASE);
    }
    return NULL;
}

static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;

    if (!f) {
        fprintf(stderr, "cannot open %s\n", path);
        exit(1);
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(1);
    }
    fclose(f);
    *len = (size_t)n;
    return buf;
}

/* Stream the FIT into the machine in 1024 byte packets, as YMODEM would */
static int stream(const struct machine *m, const uint8_t *fit, size_t len,
                  uint32_t *entry)
{
    static _Alignas(8) uint8_t fdt_buf[0x1000];
    struct fit_stream_mem mem = { .ctx = (void *)m, .range_ok = range_ok, .ptr = ptr };
    struct fit_stream s;
    int rc = 0;

    memset(sram, 0, sizeof(sram));
    memset(cpl, 0, sizeof(cpl));
    fit_stream_init(&s, "platform-fw", fdt_buf, sizeof(fdt_buf), len, &mem);
    for (size_t pos = 0; pos < len && !rc; pos += 1024) {
        size_t n = len - pos < 1024 ? len - pos : 1024;

        rc = fit_stream_write(&s, fit + pos, n);
    }
    return rc ? rc : fit_stream_finish(&s, entry);
}

int main(int argc, char **argv)
{
    size_t silicon_len, qemu_len, cpl_len;
    uint8_t *silicon_fit, *qemu_fit, *cpl_fw;
    uint32_t entry;

    if (argc != 4) {
        fprintf(stderr, "usage: %s silicon.fit qemu.fit cplfw_data.bin\n", argv[0]);
        return 1;
    }
    silicon_fit = slurp(argv[1], &silicon_len);
    qemu_fit = slurp(argv[2], &qemu_len);
    cpl_fw = slurp(argv[3], &cpl_len);
    CHECK(cpl_len <= CPL_SIZE);

    /* The silicon FIT loads cpl-fw to the CPL SRAM, and the runtime to SRAM */
    CHECK(stream(&silicon, silicon_fit, silicon_len, &entry) == 0);
    CHECK(entry == RUNTIME_LOAD);
    CHECK(CPL_LOAD_SILICON == CPL_BASE);
    CHECK(memcmp(cpl, cpl_fw, cpl_len) == 0);
    CHECK(memcmp(sram + (CPL_LOAD_QEMU - SRAM_BASE), cpl_fw, cpl_len) != 0);

    /* The QEMU FIT loads cpl-fw to SRAM and does not touch the CPL SRAM */
    CHECK(stream(&qemu, qemu_fit, qemu_len, &entry) == 0);
    CHECK(entry == RUNTIME_LOAD);
    CHECK(memcmp(sram + (CPL_LOAD_QEMU - SRAM_BASE), cpl_fw, cpl_len) == 0);
    for (size_t i = 0; i < CPL_SIZE; i++) {
        if (cpl[i]) {
            CHECK(!"the CPL SRAM was written");
            break;
        }
    }

    /* The QEMU FIT also loads on the silicon */
    CHECK(stream(&silicon, qemu_fit, qemu_len, &entry) == 0);
    CHECK(entry == RUNTIME_LOAD);

    /* The silicon FIT cannot be loaded where there is no CPL SRAM: refused */
    CHECK(stream(&qemu, silicon_fit, silicon_len, &entry) == -EINVAL);

    free(silicon_fit);
    free(qemu_fit);
    free(cpl_fw);
    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    printf("platform_fw_fit: ok\n");
    return 0;
}
