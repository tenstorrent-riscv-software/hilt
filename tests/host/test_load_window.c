/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Host-side unit tests of the windows an image may be loaded to: the check
 * itself, and the check as the NOR and SD boot path of a FIT applies it,
 * through the load_ok of a boot image. The target memory is mapped at the
 * addresses the FIT loads to, so the images really are loaded.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <libfdt.h>

#include "image/boot_image.h"
#include "image/load_window.h"
#include <crc32.h>

#define SKIP 77

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

/* Two windows, with a gap between them that is not loadable. */
#define WIN_A      0x20140000u
#define WIN_A_SIZE 0x10000u
#define WIN_B      0x20170000u
#define WIN_B_SIZE 0x1000u

static const struct load_window windows[] = {
    { WIN_A, WIN_A_SIZE },
    { WIN_B, WIN_B_SIZE },
};
#define NWIN (sizeof(windows) / sizeof(windows[0]))

static bool ok(uint32_t addr, size_t size)
{
    return load_windows_ok(windows, NWIN, addr, size);
}

static void test_windows(void)
{
    /* Inside a window */
    CHECK(ok(WIN_A, 1));
    CHECK(ok(WIN_A + 0x100, 0x200));
    CHECK(ok(WIN_B, WIN_B_SIZE));

    /* The whole window, and the last byte of it */
    CHECK(ok(WIN_A, WIN_A_SIZE));
    CHECK(ok(WIN_A + WIN_A_SIZE - 1, 1));

    /* One byte too many at either end, or past the end */
    CHECK(!ok(WIN_A, WIN_A_SIZE + 1));
    CHECK(!ok(WIN_A + 1, WIN_A_SIZE));
    CHECK(!ok(WIN_A + WIN_A_SIZE, 1));
    CHECK(!ok(WIN_A - 1, 2));
    CHECK(!ok(WIN_A - 1, 1));

    /* The gap between windows, and a range that spans it, are not loadable */
    CHECK(!ok(WIN_A + WIN_A_SIZE, 0x100));
    CHECK(!ok(WIN_A + WIN_A_SIZE - 0x10, WIN_B - WIN_A - WIN_A_SIZE + 0x20));
    CHECK(!ok(WIN_A, WIN_B + WIN_B_SIZE - WIN_A));

    /* Nowhere near */
    CHECK(!ok(0, 1));
    CHECK(!ok(0xa2140000u, 0x100));
    CHECK(!ok(0xffffffffu, 1));

    /* A range that wraps the address space */
    CHECK(!ok(0xfffffff0u, 0x20));
    CHECK(!ok(WIN_A, (size_t)0xffffffffu));

    /* Size 0 is loadable at an address in a window, and one past its end */
    CHECK(ok(WIN_A, 0));
    CHECK(ok(WIN_A + WIN_A_SIZE, 0));
    CHECK(!ok(WIN_A + WIN_A_SIZE + 1, 0));
    CHECK(!ok(WIN_A - 1, 0));

    /* No windows, nothing is loadable */
    CHECK(!load_windows_ok(NULL, 0, WIN_A, 1));

    /* A window that goes past the end of the address space admits nothing */
    {
        const struct load_window past[] = { { 0xfffffff0u, 0x20 } };

        CHECK(!load_windows_ok(past, 1, 0xfffffff0u, 0x20));
        CHECK(!load_windows_ok(past, 1, 0xfffffff0u, 0x10));
        CHECK(!load_windows_ok(past, 1, 0xfffffff0u, 1));
    }
    /* One that ends at the end of it is fine, but a range cannot go beyond */
    {
        const struct load_window top[] = { { 0xfffffff0u, 0x10 } };

        CHECK(load_windows_ok(top, 1, 0xfffffff0u, 0x10));
        CHECK(load_windows_ok(top, 1, 0xffffffffu, 1));
        CHECK(!load_windows_ok(top, 1, 0xfffffff0u, 0x11));
    }
}

/* ---- the NOR and SD path: a boot image with a load_ok ---- */

#define FW_SIZE    256u
#define EXTRA_SIZE 512u
#define FILL       0xa5

static uint8_t *mem_a, *mem_b;
static uint8_t fw_data[FW_SIZE];
static uint8_t extra_data[EXTRA_SIZE];
static _Alignas(8) uint8_t medium[0x2000]; /* the FIT, as on the boot medium */
static _Alignas(8) uint8_t fdt_buf[0x1000];
static unsigned reads;
static unsigned data_reads; /* reads of image data, after the FDT */
static size_t fdt_len;

/* The entry point of the firmware, if it is not where it loads */
static bool entry_set;
static uint32_t fw_entry;
/* "extra" is a second firmware image of the configuration, not a loadable */
static bool extra_is_fw;

static void add_image(void *fdt, const char *name, uint32_t load, uint32_t offset,
                      const uint8_t *data, uint32_t size)
{
    CHECK(fdt_begin_node(fdt, name) == 0);
    CHECK(fdt_property_string(fdt, "type", "firmware") == 0);
    CHECK(fdt_property_string(fdt, "arch", "riscv") == 0);
    CHECK(fdt_property_string(fdt, "compression", "none") == 0);
    CHECK(fdt_property_u32(fdt, "load", load) == 0);
    CHECK(fdt_property_u32(fdt, "entry",
                           entry_set && !strcmp(name, "fw") ? fw_entry : load) == 0);
    CHECK(fdt_property_u32(fdt, "data-offset", offset) == 0);
    CHECK(fdt_property_u32(fdt, "data-size", size) == 0);
    CHECK(fdt_begin_node(fdt, "hash-1") == 0);
    CHECK(fdt_property_string(fdt, "algo", "crc32") == 0);
    CHECK(fdt_property_u32(fdt, "value", crc32_calc(data, size)) == 0);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_end_node(fdt) == 0);
}

/* A firmware image and a loadable, to be loaded where the arguments say */
static void build_fit(uint32_t fw_load, uint32_t extra_load)
{
    void *fdt = medium;

    memset(medium, 0, sizeof(medium));
    CHECK(fdt_create(fdt, 0x800) == 0);
    CHECK(fdt_finish_reservemap(fdt) == 0);
    CHECK(fdt_begin_node(fdt, "") == 0);
    CHECK(fdt_begin_node(fdt, "images") == 0);
    add_image(fdt, "fw", fw_load, 0, fw_data, FW_SIZE);
    add_image(fdt, "extra", extra_load, FW_SIZE, extra_data, EXTRA_SIZE);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_begin_node(fdt, "configurations") == 0);
    CHECK(fdt_property_string(fdt, "default", "conf") == 0);
    CHECK(fdt_begin_node(fdt, "conf") == 0);
    if (extra_is_fw) {
        CHECK(fdt_property(fdt, "firmware", "fw\0extra", 9) == 0);
    } else {
        CHECK(fdt_property_string(fdt, "firmware", "fw") == 0);
        CHECK(fdt_property_string(fdt, "loadables", "extra") == 0);
    }
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_finish(fdt) == 0);

    fdt_len = (fdt_totalsize(fdt) + 3u) & ~3u;
    memcpy(medium + fdt_len, fw_data, FW_SIZE);
    memcpy(medium + fdt_len + FW_SIZE, extra_data, EXTRA_SIZE);
}

static int read_medium(void *ctx, uint32_t offset, void *buf, size_t len)
{
    (void)ctx;
    reads++;
    if (offset >= fdt_len) {
        data_reads++;
    }
    if (offset > sizeof(medium) || len > sizeof(medium) - offset) {
        return -EIO;
    }
    memcpy(buf, medium + offset, len);
    return 0;
}

static const struct boot_image fit_image = {
    .name = "test-fw",
    .is_fit = true,
    .load_addr = (uintptr_t)fdt_buf,
    .fdt_max_size = sizeof(fdt_buf),
    .max_size = sizeof(medium),
    .load_ok = ok,
};

static int load(const struct boot_image *image, uint32_t *entry)
{
    memset(mem_a, FILL, WIN_A_SIZE);
    memset(mem_b, FILL, WIN_B_SIZE);
    reads = data_reads = 0;
    *entry = 0xdeadbeef;
    return boot_image_load_image(image, read_medium, medium, entry);
}

static bool untouched(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] != FILL) {
            return false;
        }
    }
    return true;
}

static void test_fit_load_ok(void)
{
    uint32_t entry;

    /* Both images inside the windows */
    build_fit(WIN_A, WIN_B);
    CHECK(load(&fit_image, &entry) == 0);
    CHECK(entry == WIN_A);
    CHECK(memcmp(mem_a, fw_data, FW_SIZE) == 0);
    CHECK(memcmp(mem_b, extra_data, EXTRA_SIZE) == 0);

    /* Each ending exactly at the end of its window */
    build_fit(WIN_A + WIN_A_SIZE - FW_SIZE, WIN_B + WIN_B_SIZE - EXTRA_SIZE);
    CHECK(load(&fit_image, &entry) == 0);
    CHECK(memcmp(mem_a + WIN_A_SIZE - FW_SIZE, fw_data, FW_SIZE) == 0);
    CHECK(memcmp(mem_b + WIN_B_SIZE - EXTRA_SIZE, extra_data, EXTRA_SIZE) == 0);

    /* One byte past the end of the window: nothing of it is read or written */
    build_fit(WIN_A + WIN_A_SIZE - FW_SIZE + 1, WIN_B);
    CHECK(load(&fit_image, &entry) == -EINVAL);
    CHECK(data_reads == 0);
    CHECK(untouched(mem_a, WIN_A_SIZE) && untouched(mem_b, WIN_B_SIZE));

    /* Starting one byte before the window */
    build_fit(WIN_A - 1, WIN_B);
    CHECK(load(&fit_image, &entry) == -EINVAL);
    CHECK(data_reads == 0);
    CHECK(untouched(mem_a, WIN_A_SIZE) && untouched(mem_b, WIN_B_SIZE));

    /* The loadable is refused after the firmware has been loaded */
    build_fit(WIN_A, WIN_B + WIN_B_SIZE - EXTRA_SIZE + 1);
    CHECK(load(&fit_image, &entry) == -EINVAL);
    CHECK(memcmp(mem_a, fw_data, FW_SIZE) == 0);
    CHECK(untouched(mem_b, WIN_B_SIZE));

    /* The loadable spans the gap between the windows */
    build_fit(WIN_A, WIN_A + WIN_A_SIZE - EXTRA_SIZE / 2);
    CHECK(load(&fit_image, &entry) == -EINVAL);
    CHECK(untouched(mem_b, WIN_B_SIZE));

    /* Outside every window, where nothing is mapped */
    build_fit(0x30000000u, WIN_B);
    CHECK(load(&fit_image, &entry) == -EINVAL);
    CHECK(data_reads == 0);
}

static void test_fit_entry(void)
{
    uint32_t entry;

    /* Inside the firmware, at its first and last byte, and in the loadable */
    entry_set = true;
    build_fit(WIN_A, WIN_B);
    for (size_t i = 0; i < 3; i++) {
        static const uint32_t at[3] = { WIN_A, WIN_A + FW_SIZE - 1, WIN_B + 4 };

        fw_entry = at[i];
        build_fit(WIN_A, WIN_B);
        CHECK(load(&fit_image, &entry) == 0);
        CHECK(entry == at[i]);
    }

    /* One byte past the firmware, and one byte before it, in the window but not
     * in an image: nothing is read or written */
    for (size_t i = 0; i < 4; i++) {
        static const uint32_t at[4] = { WIN_A + FW_SIZE, WIN_A + 0x4000,
                                        WIN_B + EXTRA_SIZE, 0 };

        fw_entry = at[i];
        build_fit(WIN_A, WIN_B);
        CHECK(load(&fit_image, &entry) == -EINVAL);
        CHECK(data_reads == 0);
        CHECK(untouched(mem_a, WIN_A_SIZE) && untouched(mem_b, WIN_B_SIZE));
    }

    /*
     * A second firmware image is not loaded, so an entry point in it is
     * refused, and nothing is read or written. One in the first is fine.
     */
    extra_is_fw = true;
    fw_entry = WIN_B + 4;
    build_fit(WIN_A, WIN_B);
    CHECK(load(&fit_image, &entry) == -EINVAL);
    CHECK(data_reads == 0);
    CHECK(untouched(mem_a, WIN_A_SIZE) && untouched(mem_b, WIN_B_SIZE));

    fw_entry = WIN_A + 4;
    build_fit(WIN_A, WIN_B);
    CHECK(load(&fit_image, &entry) == 0);
    CHECK(entry == WIN_A + 4);
    CHECK(untouched(mem_b, WIN_B_SIZE));
    extra_is_fw = false;
    entry_set = false;
}

static void *map_at(uint32_t addr, size_t size)
{
    void *p = mmap((void *)(uintptr_t)addr, size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);

    return p == MAP_FAILED || p != (void *)(uintptr_t)addr ? NULL : p;
}

int main(void)
{
    for (size_t i = 0; i < FW_SIZE; i++) {
        fw_data[i] = (uint8_t)(i * 7 + 1);
    }
    for (size_t i = 0; i < EXTRA_SIZE; i++) {
        extra_data[i] = (uint8_t)(i * 13 + 5);
    }

    test_windows();

    mem_a = map_at(WIN_A, WIN_A_SIZE);
    mem_b = map_at(WIN_B, WIN_B_SIZE);
    if (!mem_a || !mem_b) {
        fprintf(stderr, "cannot map the target addresses, skipping the load tests\n");
        return failures ? 1 : SKIP;
    }
    test_fit_load_ok();
    test_fit_entry();

    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    printf("load_window: ok\n");
    return 0;
}
