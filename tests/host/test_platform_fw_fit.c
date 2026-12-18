/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Host-side test of the placeholder platform-fw FIT. It is streamed through
 * fit_stream as the UART boot receives it, into a model of the memory the SRAM
 * stage may load to, and has to load with its hashes good, with cpl-fw in the
 * CPL SRAM, where its DTS says. Without the CPL SRAM it must be refused.
 *
 * Usage: test_platform_fw_fit platform-fw.fit cplfw_data.bin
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

/* Where the DTS puts the runtime. cpl-fw goes to the base of the CPL SRAM. */
#define RUNTIME_LOAD 0x20150000u

static uint8_t sram[SRAM_SIZE];
static uint8_t cpl[CPL_SIZE];

/* What a machine can be loaded to: its windows, and whether the CPL SRAM exists */
struct machine {
    const struct load_window *windows;
    size_t nwindows;
    bool has_cpl;
};

static const struct load_window windows[] = {
    { SRAM_BASE, SRAM_SIZE },
    { CPL_BASE, CPL_SIZE },
};

static const struct machine atlantis = { windows, 2, true };
static const struct machine no_cpl = { windows, 1, false };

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
    size_t fit_len, cpl_len;
    uint8_t *fit, *cpl_fw;
    uint32_t entry;

    if (argc != 3) {
        fprintf(stderr, "usage: %s platform-fw.fit cplfw_data.bin\n", argv[0]);
        return 1;
    }
    fit = slurp(argv[1], &fit_len);
    cpl_fw = slurp(argv[2], &cpl_len);
    CHECK(cpl_len <= CPL_SIZE);

    /* The FIT loads cpl-fw to the CPL SRAM, and the runtime to SRAM */
    CHECK(stream(&atlantis, fit, fit_len, &entry) == 0);
    CHECK(entry == RUNTIME_LOAD);
    CHECK(memcmp(cpl, cpl_fw, cpl_len) == 0);

    /* It cannot be loaded where there is no CPL SRAM: refused */
    CHECK(stream(&no_cpl, fit, fit_len, &entry) == -EINVAL);

    free(fit);
    free(cpl_fw);
    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    printf("platform_fw_fit: ok\n");
    return 0;
}
