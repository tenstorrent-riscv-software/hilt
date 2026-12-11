/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 *
 * Host-side unit tests for receiving a FIT as a stream: each image has to land
 * at its load address however the stream is cut into chunks.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libfdt.h>

#include "image/fit_stream.h"
#include <crc32.h>

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

/* Fake target memory: [MEM_BASE, MEM_BASE + MEM_SIZE) can be loaded to. */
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

static bool any_range_ok(void *ctx, uint32_t addr, size_t size)
{
    (void)ctx;
    (void)addr;
    (void)size;
    return true;
}

static const struct fit_stream_mem mem_ops = { .range_ok = range_ok, .ptr = ptr };
/* Memory that allows everything: only the addresses it can map are loadable. */
static const struct fit_stream_mem permissive_ops = { .range_ok = any_range_ok,
                                                      .ptr = ptr };
/* Memory that cannot say what is loadable. */
static const struct fit_stream_mem no_check_ops = { .ptr = ptr };
static const struct fit_stream_mem *cur_mem = &mem_ops;

#define FW_SIZE    700u
#define EXTRA_SIZE 1500u

struct image_spec {
    uint32_t offset; /* data-offset, from the end of the FDT */
    uint32_t load;
    bool entry_set; /* the entry is not the load address */
    uint32_t entry;
};

struct fit_opts {
    struct image_spec fw;
    struct image_spec extra;
    bool no_extra;
    bool extra_is_fw;    /* "extra" is a second firmware image, not a loadable */
    uint32_t extra_size; /* default EXTRA_SIZE */
};

static uint8_t fw_data[FW_SIZE];
static uint8_t extra_data[EXTRA_SIZE];
static _Alignas(8) uint8_t fit[0x4000]; /* the whole FIT */
static size_t fit_len;
static _Alignas(8) uint8_t fdt_buf[0x1000];

static void add_image(void *fdt, const char *name, const struct image_spec *spec,
                      const uint8_t *data, uint32_t size)
{
    CHECK(fdt_begin_node(fdt, name) == 0);
    CHECK(fdt_property_string(fdt, "type", "firmware") == 0);
    CHECK(fdt_property_string(fdt, "arch", "riscv") == 0);
    CHECK(fdt_property_string(fdt, "compression", "none") == 0);
    CHECK(fdt_property_u32(fdt, "load", spec->load) == 0);
    CHECK(fdt_property_u32(fdt, "entry", spec->entry_set ? spec->entry : spec->load) ==
          0);
    CHECK(fdt_property_u32(fdt, "data-offset", spec->offset) == 0);
    CHECK(fdt_property_u32(fdt, "data-size", size) == 0);
    CHECK(fdt_begin_node(fdt, "hash-1") == 0);
    CHECK(fdt_property_string(fdt, "algo", "crc32") == 0);
    CHECK(fdt_property_u32(fdt, "value", crc32_calc(data, size)) == 0);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_end_node(fdt) == 0);
}

/* Build the FIT in `fit`, with the images' data after the FDT. */
static void build_fit(const struct fit_opts *o)
{
    uint32_t extra_size = o->extra_size ? o->extra_size : EXTRA_SIZE;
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
    add_image(fdt, "fw", &o->fw, fw_data, FW_SIZE);
    if (!o->no_extra)
        add_image(fdt, "extra", &o->extra, extra_data, extra_size);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_begin_node(fdt, "configurations") == 0);
    CHECK(fdt_property_string(fdt, "default", "conf") == 0);
    CHECK(fdt_begin_node(fdt, "conf") == 0);
    if (o->extra_is_fw) {
        CHECK(fdt_property(fdt, "firmware", "fw\0extra", 9) == 0);
    } else {
        CHECK(fdt_property_string(fdt, "firmware", "fw") == 0);
        if (!o->no_extra)
            CHECK(fdt_property_string(fdt, "loadables", "extra") == 0);
    }
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_end_node(fdt) == 0);
    CHECK(fdt_finish(fdt) == 0);

    fdt_len = (fdt_totalsize(fdt) + 3u) & ~3u;
    memcpy(fit + fdt_len + o->fw.offset, fw_data, FW_SIZE);
    if (!o->no_extra)
        memcpy(fit + fdt_len + o->extra.offset, extra_data, extra_size);
    fit_len = fdt_len + (o->fw.offset + FW_SIZE > o->extra.offset + extra_size
                             ? o->fw.offset + FW_SIZE
                             : o->extra.offset + extra_size);
    if (o->no_extra)
        fit_len = fdt_len + o->fw.offset + FW_SIZE;
}

/*
 * What the stream prints is what goes to stdout. Writing to a stream must print
 * nothing, as the console may be the line the data arrives on, and the reason
 * for a failure is only printed by fit_stream_report(), once.
 */
static int captured_fd = -1;
static int saved_stdout = -1;
static FILE *captured;

static void capture_begin(void)
{
    fflush(stdout);
    captured = tmpfile();
    saved_stdout = dup(STDOUT_FILENO);
    captured_fd = fileno(captured);
    dup2(captured_fd, STDOUT_FILENO);
}

/* Stop capturing. Returns how many bytes were printed. */
static long capture_end(void)
{
    long n;

    fflush(stdout);
    n = lseek(captured_fd, 0, SEEK_END);
    dup2(saved_stdout, STDOUT_FILENO);
    close(saved_stdout);
    fclose(captured);
    return n;
}

static int write_quiet(struct fit_stream *s, const uint8_t *data, size_t len)
{
    int rc;

    capture_begin();
    rc = fit_stream_write(s, data, len);
    CHECK(capture_end() == 0);
    return rc;
}

/*
 * Stream the FIT in chunks of chunk bytes. Returns the first error, or the
 * result of finishing the stream. Stops feeding at an error, as the caller does.
 */
static int run_partial(size_t total, size_t feed, size_t chunk, uint32_t *entry)
{
    struct fit_stream s;
    int rc = 0;

    memset(memory, MEM_FILL, sizeof(memory));
    memset(fdt_buf, 0, sizeof(fdt_buf));
    fit_stream_init(&s, "test", fdt_buf, sizeof(fdt_buf), total, cur_mem);
    for (size_t pos = 0; pos < feed && !rc; pos += chunk) {
        size_t n = feed - pos < chunk ? feed - pos : chunk;

        rc = write_quiet(&s, fit + pos, n);
    }
    return rc ? rc : fit_stream_finish(&s, entry);
}

static int run(size_t total, size_t chunk, uint32_t *entry)
{
    return run_partial(total, total, chunk, entry);
}

static bool memory_untouched(void)
{
    for (size_t i = 0; i < sizeof(memory); i++)
        if (memory[i] != MEM_FILL)
            return false;
    return true;
}

static const size_t chunks[] = { 1, 3, 7, 40, 64, 128, 1000, 1024, 0x4000 };

static void test_two_images(const struct fit_opts *o, bool gap)
{
    (void)gap;
    build_fit(o);
    for (size_t c = 0; c < sizeof(chunks) / sizeof(chunks[0]); c++) {
        uint32_t entry = 1;

        CHECK(run(fit_len, chunks[c], &entry) == 0);
        CHECK(entry == o->fw.load);
        CHECK(memcmp(memory + (o->fw.load - MEM_BASE), fw_data, FW_SIZE) == 0);
        CHECK(memcmp(memory + (o->extra.load - MEM_BASE), extra_data, EXTRA_SIZE) == 0);
    }
}

static void test_in_order(void)
{
    struct fit_opts o = {
        .fw = { .offset = 0, .load = MEM_BASE },
        .extra = { .offset = FW_SIZE, .load = MEM_BASE + 0x1000 },
    };

    test_two_images(&o, false);
}

static void test_gap_between_images(void)
{
    /* Padding between the images is read and dropped. */
    struct fit_opts o = {
        .fw = { .offset = 0, .load = MEM_BASE },
        .extra = { .offset = 0x400, .load = MEM_BASE + 0x1000 },
    };

    test_two_images(&o, true);
}

static void test_out_of_order(void)
{
    /* The firmware sits after the loadable in the file. */
    struct fit_opts o = {
        .fw = { .offset = 0x600, .load = MEM_BASE + 0x800 },
        .extra = { .offset = 0, .load = MEM_BASE + 0x2000 },
    };

    test_two_images(&o, false);
}

static void test_adjacent_in_memory(void)
{
    /* One ends where the next begins, and the second ends at the end of memory. */
    struct fit_opts o = {
        .fw = { .offset = 0, .load = MEM_BASE + MEM_SIZE - FW_SIZE - EXTRA_SIZE },
        .extra = { .offset = FW_SIZE, .load = MEM_BASE + MEM_SIZE - EXTRA_SIZE },
    };

    test_two_images(&o, false);
}

static void test_one_image(void)
{
    struct fit_opts o = { .fw = { .offset = 0, .load = MEM_BASE }, .no_extra = true };
    uint32_t entry = 0;

    build_fit(&o);
    CHECK(run(fit_len, 1, &entry) == 0);
    CHECK(entry == MEM_BASE);
    CHECK(memcmp(memory, fw_data, FW_SIZE) == 0);
}

/* Only the first firmware image is loaded, and the entry has to be in it or a loadable. */
static void test_second_firmware(void)
{
    struct fit_opts o = {
        .fw = { .offset = 0, .load = MEM_BASE },
        .extra = { .offset = FW_SIZE, .load = MEM_BASE + 0x1000 },
        .extra_is_fw = true,
    };
    uint32_t entry = 0;

    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == 0);
    CHECK(entry == MEM_BASE);
    CHECK(memcmp(memory, fw_data, FW_SIZE) == 0);
    /* The second one is dropped from the stream, not written */
    for (size_t i = 0; i < EXTRA_SIZE; i++)
        CHECK(memory[0x1000 + i] == MEM_FILL);

    /* An entry in it is not an entry in what is loaded */
    o.fw.entry_set = true;
    o.fw.entry = MEM_BASE + 0x1000 + 4;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
}

static void test_corrupt_data(void)
{
    struct fit_opts o = {
        .fw = { .offset = 0, .load = MEM_BASE },
        .extra = { .offset = FW_SIZE, .load = MEM_BASE + 0x1000 },
    };
    uint32_t entry = 0;
    size_t fdt_len;

    build_fit(&o);
    fdt_len = (fdt_totalsize(fit) + 3u) & ~3u;
    fit[fdt_len + FW_SIZE + 10] ^= 0x40; /* in the second image */
    CHECK(run(fit_len, 128, &entry) == -EBADMSG);
    /* The first image was complete, and fine. */
    CHECK(memcmp(memory, fw_data, FW_SIZE) == 0);
}

static void test_rejected_before_any_write(void)
{
    uint32_t entry = 0;
    struct fit_opts o;

    /* A load address outside the allowed memory */
    o = (struct fit_opts){
        .fw = { .offset = 0, .load = MEM_BASE },
        .extra = { .offset = FW_SIZE, .load = MEM_BASE - 0x100 },
    };
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());

    /* An image running past the end */
    o.extra.load = MEM_BASE + MEM_SIZE - EXTRA_SIZE + 1;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());

    /* Two images in the same memory */
    o.extra.load = MEM_BASE + FW_SIZE - 1;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());

    /* Two images in the same bytes of the FIT */
    o.extra = (struct image_spec){ .offset = FW_SIZE - 1, .load = MEM_BASE + 0x1000 };
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EBADMSG);
    CHECK(memory_untouched());
}

static void test_bad_streams(void)
{
    struct fit_opts o = {
        .fw = { .offset = 0, .load = MEM_BASE },
        .extra = { .offset = FW_SIZE, .load = MEM_BASE + 0x1000 },
    };
    uint32_t entry = 0;
    struct fit_stream s;

    build_fit(&o);

    /* Ends early, in the middle of the second image */
    CHECK(run_partial(fit_len, fit_len - 100, 128, &entry) == -EBADMSG);
    /* Ends inside the FDT */
    CHECK(run_partial(fit_len, 100, 7, &entry) == -EBADMSG);
    /* Announced as smaller than its own FDT */
    CHECK(run(100, 7, &entry) == -ENOSPC);

    /* Not a FIT */
    memset(fit, 0x5a, 200);
    CHECK(run(200, 16, &entry) == -EBADMSG);
    build_fit(&o);

    /* An FDT that does not fit its buffer */
    memset(memory, MEM_FILL, sizeof(memory));
    fit_stream_init(&s, "test", fdt_buf, 100, fit_len, &mem_ops);
    CHECK(write_quiet(&s, fit, fit_len) == -ENOSPC);
    /* and after an error nothing more is taken */
    CHECK(write_quiet(&s, fit, 1) == -EIO);
    /* The reason for it was kept, and is printed once, by fit_stream_report() */
    capture_begin();
    fit_stream_report(&s);
    CHECK(capture_end() > 0);
    capture_begin();
    fit_stream_report(&s);
    CHECK(capture_end() == 0);

    /* More data than the size it was announced with */
    fit_stream_init(&s, "test", fdt_buf, sizeof(fdt_buf), fit_len - 1, &mem_ops);
    CHECK(write_quiet(&s, fit, fit_len) == -EBADMSG);

    /*
     * A buffer too small for the header of the FDT: refused before a byte of
     * it is copied, so nothing is written into the buffer or past its end.
     */
    {
        static const size_t sizes[] = { 0, 1, FIT_FDT_HEADER_SIZE - 1 };
        uint8_t small[2 * FIT_FDT_HEADER_SIZE];

        for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
            memset(small, 0xa5, sizeof(small));
            fit_stream_init(&s, "test", small, sizes[i], fit_len, &mem_ops);
            CHECK(write_quiet(&s, fit, fit_len) == -ENOSPC);
            for (size_t b = 0; b < sizeof(small); b++) {
                CHECK(small[b] == 0xa5);
            }
        }
        /* and a buffer of exactly the header is not too small */
        fit_stream_init(&s, "test", small, FIT_FDT_HEADER_SIZE, fit_len, &mem_ops);
        CHECK(write_quiet(&s, fit, FIT_FDT_HEADER_SIZE) == -ENOSPC);
        CHECK(memcmp(small, fit, FIT_FDT_HEADER_SIZE) == 0);
    }
}

static void test_defence_in_depth(void)
{
    uint32_t entry = 0;
    struct fit_opts o = {
        .fw = { .offset = 0, .load = MEM_BASE },
        .extra = { .offset = FW_SIZE, .load = MEM_BASE + 0x1000 },
    };

    /* Memory with no way to check a range loads nothing */
    cur_mem = &no_check_ops;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());

    /* A range check that allows everything is not relied on alone: an address
     * the memory cannot map, or a range that runs past the end of it. */
    cur_mem = &permissive_ops;
    o.extra.load = MEM_BASE + MEM_SIZE; /* past the end */
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());
    o.extra.load = MEM_BASE + MEM_SIZE - EXTRA_SIZE + 1; /* the end is past it */
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());

    /* An address range that wraps around the 32 bit address space */
    o.extra.load = 0xfffffff0u;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());

    /* Two images whose ends wrap onto each other */
    o.fw.load = 0xffffff00u;
    o.extra.load = 0xfffffe00u;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());
    cur_mem = &mem_ops;
}

static void test_entry_point(void)
{
    uint32_t entry = 0;
    struct fit_opts o = {
        .fw = { .offset = 0, .load = MEM_BASE },
        .extra = { .offset = FW_SIZE, .load = MEM_BASE + 0x1000 },
    };

    /* Inside the firmware, at its first and last byte */
    o.fw.entry_set = true;
    o.fw.entry = MEM_BASE + 0x10;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == 0);
    CHECK(entry == MEM_BASE + 0x10);
    o.fw.entry = MEM_BASE + FW_SIZE - 1;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == 0);
    CHECK(entry == MEM_BASE + FW_SIZE - 1);

    /* Inside the loadable, which is loaded too */
    o.fw.entry = MEM_BASE + 0x1000 + 4;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == 0);
    CHECK(entry == MEM_BASE + 0x1000 + 4);

    /* One byte past the end of the firmware, and before its start: refused
     * before anything is written */
    o.fw.entry = MEM_BASE + FW_SIZE;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());
    o.fw.entry = MEM_BASE - 1;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());

    /* In memory that can be loaded to, but that nothing in the FIT loads */
    o.fw.entry = MEM_BASE + 0x2000;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());

    /* An entry point in no memory at all */
    o.fw.entry = 0;
    build_fit(&o);
    CHECK(run(fit_len, 128, &entry) == -EINVAL);
    CHECK(memory_untouched());
}

int main(void)
{
    test_in_order();
    test_gap_between_images();
    test_out_of_order();
    test_adjacent_in_memory();
    test_one_image();
    test_second_firmware();
    test_corrupt_data();
    test_rejected_before_any_write();
    test_bad_streams();
    test_defence_in_depth();
    test_entry_point();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("all fit stream tests passed");
    return 0;
}
