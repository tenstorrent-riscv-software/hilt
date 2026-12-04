/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Host-side unit tests for the block device layer.
 *
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/block.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

#define BLOCK_SIZE  512u
#define DISK_BLOCKS 16u
#define DISK_SIZE   (DISK_BLOCKS * BLOCK_SIZE)

/* A device in memory, with whatever block size the test gives it. */
struct ram_disk {
    uint32_t block_size;
    uint64_t fail_lba;  /* reads that include this block fail */
    unsigned int reads; /* calls to the read function */
    uint8_t data[DISK_SIZE];
};

static struct ram_disk disk;
static uint8_t bounce[BLOCK_SIZE];

static int ram_read(void *ctx, uint64_t lba, void *buf, size_t count)
{
    struct ram_disk *d = ctx;

    d->reads++;
    if (d->fail_lba >= lba && d->fail_lba < lba + count) {
        return -EIO;
    }
    memcpy(buf, d->data + lba * d->block_size, count * d->block_size);
    return 0;
}

static struct block_dev make_dev(uint32_t block_size)
{
    struct block_dev dev = {
        .ctx = &disk,
        .block_size = block_size,
        .blocks = DISK_SIZE / block_size,
        .bounce = block_size > 1 ? bounce : NULL,
        .read = ram_read,
    };

    disk.block_size = block_size;
    disk.fail_lba = UINT64_MAX;
    disk.reads = 0;
    /* A pattern that does not repeat with the block size. */
    for (size_t i = 0; i < DISK_SIZE; i++) {
        disk.data[i] = (uint8_t)(i * 7 + i / 251);
    }
    return dev;
}

/* Read a byte range and check it, and that nothing around it was written. */
static void check_range(const struct block_dev *dev, uint64_t offset, size_t len,
                        unsigned int want_reads)
{
    static uint8_t buf[DISK_SIZE + 2];

    memset(buf, 0xa5, sizeof(buf));
    disk.reads = 0;
    CHECK(block_read(dev, offset, buf + 1, len) == 0);
    CHECK(memcmp(buf + 1, disk.data + offset, len) == 0);
    CHECK(buf[0] == 0xa5);
    CHECK(buf[len + 1] == 0xa5);
    CHECK(disk.reads == want_reads);
}

static void test_read_blocks(void)
{
    struct block_dev dev = make_dev(BLOCK_SIZE);
    uint8_t buf[2 * BLOCK_SIZE];

    CHECK(block_read_blocks(&dev, 3, buf, 2) == 0);
    CHECK(memcmp(buf, disk.data + 3 * BLOCK_SIZE, sizeof(buf)) == 0);

    /* The last block, and nothing at the end of the device. */
    CHECK(block_read_blocks(&dev, DISK_BLOCKS - 1, buf, 1) == 0);
    CHECK(block_read_blocks(&dev, DISK_BLOCKS, buf, 0) == 0);

    CHECK(block_read_blocks(&dev, DISK_BLOCKS - 1, buf, 2) == -ERANGE);
    CHECK(block_read_blocks(&dev, DISK_BLOCKS, buf, 1) == -ERANGE);
    CHECK(block_read_blocks(&dev, UINT64_MAX, buf, 2) == -ERANGE);

    disk.fail_lba = 4;
    CHECK(block_read_blocks(&dev, 3, buf, 2) == -EIO);
}

static void test_read_bytes(void)
{
    struct block_dev dev = make_dev(BLOCK_SIZE);

    /* Whole blocks go straight to the buffer in one read. */
    check_range(&dev, 0, BLOCK_SIZE, 1);
    check_range(&dev, 2 * BLOCK_SIZE, 3 * BLOCK_SIZE, 1);
    check_range(&dev, 0, DISK_SIZE, 1);

    /* Part of one block. */
    check_range(&dev, 0, 1, 1);
    check_range(&dev, 10, 20, 1);
    check_range(&dev, BLOCK_SIZE - 1, 1, 1);
    check_range(&dev, 5 * BLOCK_SIZE + 100, BLOCK_SIZE - 100, 1);

    /* A partial block at the start, at the end and at both. */
    check_range(&dev, 100, 2 * BLOCK_SIZE - 100, 2);
    check_range(&dev, BLOCK_SIZE, BLOCK_SIZE + 1, 2);
    check_range(&dev, BLOCK_SIZE - 1, 2, 2);
    check_range(&dev, 100, 3 * BLOCK_SIZE, 3);
    check_range(&dev, DISK_SIZE - 700, 700, 2);

    check_range(&dev, 123, 0, 0);
}

static void test_read_bytes_errors(void)
{
    struct block_dev dev = make_dev(BLOCK_SIZE);
    uint8_t buf[2 * BLOCK_SIZE];

    /* Past the end, whichever part of the range it is that sticks out. */
    CHECK(block_read(&dev, DISK_SIZE, buf, 1) == -ERANGE);
    CHECK(block_read(&dev, DISK_SIZE - 1, buf, 2) == -ERANGE);
    CHECK(block_read(&dev, DISK_SIZE - BLOCK_SIZE, buf, BLOCK_SIZE + 1) == -ERANGE);
    CHECK(block_read(&dev, DISK_SIZE - 100, buf, BLOCK_SIZE) == -ERANGE);
    CHECK(block_read(&dev, UINT64_MAX, buf, 2) == -ERANGE);

    /* A failed read of the first, middle or last block of a range. */
    disk.fail_lba = 1;
    CHECK(block_read(&dev, BLOCK_SIZE + 1, buf, BLOCK_SIZE) == -EIO);
    CHECK(block_read(&dev, 1, buf, 2 * BLOCK_SIZE) == -EIO);
    CHECK(block_read(&dev, BLOCK_SIZE, buf, 1) == -EIO);
    CHECK(block_read(&dev, 2 * BLOCK_SIZE, buf, 1) == 0);

    /* Partial blocks need the bounce buffer, whole ones do not. */
    dev = make_dev(BLOCK_SIZE);
    dev.bounce = NULL;
    CHECK(block_read(&dev, BLOCK_SIZE, buf, BLOCK_SIZE) == 0);
    CHECK(block_read(&dev, 1, buf, BLOCK_SIZE) == -EINVAL);
    CHECK(block_read(&dev, 0, buf, 1) == -EINVAL);
}

/* A byte addressable device, such as NOR flash. */
static void test_byte_blocks(void)
{
    struct block_dev dev = make_dev(1);

    CHECK(dev.bounce == NULL);
    check_range(&dev, 0, 1, 1);
    check_range(&dev, 1234, 2345, 1);
    check_range(&dev, 0, DISK_SIZE, 1);
    CHECK(block_read(&dev, DISK_SIZE - 1, bounce, 2) == -ERANGE);
}

static void test_bad_device(void)
{
    struct block_dev dev = make_dev(BLOCK_SIZE);
    uint8_t buf[BLOCK_SIZE];

    CHECK(block_read(NULL, 0, buf, 1) == -EINVAL);
    CHECK(block_read(&dev, 0, NULL, 1) == -EINVAL);
    CHECK(block_read_blocks(NULL, 0, buf, 1) == -EINVAL);
    CHECK(block_read_blocks(&dev, 0, NULL, 1) == -EINVAL);

    dev.block_size = 0;
    CHECK(block_read(&dev, 0, buf, 1) == -EINVAL);
    dev.block_size = 500;
    CHECK(block_read(&dev, 0, buf, 1) == -EINVAL);
    CHECK(block_read_blocks(&dev, 0, buf, 1) == -EINVAL);

    dev = make_dev(BLOCK_SIZE);
    dev.read = NULL;
    CHECK(block_read(&dev, 0, buf, 1) == -EINVAL);
}

int main(void)
{
    test_read_blocks();
    test_read_bytes();
    test_read_bytes_errors();
    test_byte_blocks();
    test_bad_device();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    printf("all checks passed\n");
    return EXIT_SUCCESS;
}
