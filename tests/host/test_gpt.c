/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Host-side unit tests for the GPT parser.
 *
 * Usage: test_gpt <sd.img> <hilt.simg>
 *   sd.img     an SD card image from tools/mksd.py with hilt.simg in it
 *
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "block/block.h"
#include "block/gpt.h"
#include <crc32.h>
#include <platform/layout.h>

static int failures;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            failures++;                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                 \
    } while (0)

#define BLOCK_SIZE    GPT_BLOCK_SIZE
#define DISK_BLOCKS   64u
#define HEADER_SIZE   92u
#define NAME_LEN      36

/* A name as long as a partition name can be. */
#define LONG_NAME     "abcdefghijklmnopqrstuvwxyz0123456789"

/* What to build; the zero value is a valid disk. */
struct gpt_opts {
    uint32_t num_entries;  /* default 8 */
    uint32_t entry_size;   /* default 128 */
    uint64_t last_usable;  /* default: the block before the backup entries */
};

/* A device in memory. */
struct ram_disk {
    uint64_t blocks;
    uint64_t fail_lba; /* reads that include this block fail */
    uint8_t *data;
};

static uint8_t disk_data[DISK_BLOCKS * BLOCK_SIZE];
static struct ram_disk disk = { .data = disk_data };
static struct block_dev dev;

/* The disk being built */
static uint32_t num_entries;
static uint32_t entry_size;
static uint64_t entries_blocks;

static int ram_read(void *ctx, uint64_t lba, void *buf, size_t count)
{
    struct ram_disk *d = ctx;

    if (d->fail_lba >= lba && d->fail_lba < lba + count) {
        return -EIO;
    }
    memcpy(buf, d->data + lba * BLOCK_SIZE, count * BLOCK_SIZE);
    return 0;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static void put_le64(uint8_t *p, uint64_t v)
{
    put_le32(p, (uint32_t)v);
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static uint8_t *block(uint64_t lba)
{
    return disk_data + lba * BLOCK_SIZE;
}

static uint8_t *primary_header(void)
{
    return block(1);
}

static uint8_t *backup_header(void)
{
    return block(DISK_BLOCKS - 1);
}

static uint8_t *primary_entry(uint32_t index)
{
    return block(2) + index * entry_size;
}

static uint64_t backup_entries_lba(void)
{
    return DISK_BLOCKS - 1 - entries_blocks;
}

/* Recompute the CRC of a header after a test has changed it. */
static void seal_header(uint8_t *hdr)
{
    put_le32(hdr + 16, 0);
    put_le32(hdr + 16, crc32_calc(hdr, HEADER_SIZE));
}

/* Recompute the CRC of the primary entries after a test has changed them. */
static void seal_entries(void)
{
    put_le32(primary_header() + 88,
             crc32_calc(block(2), num_entries * entry_size));
    seal_header(primary_header());
}

static void write_header(uint64_t my_lba, uint64_t alternate_lba,
                         uint64_t entries_lba, const struct gpt_opts *o)
{
    uint8_t *hdr = block(my_lba);

    memcpy(hdr, "EFI PART", 8);
    put_le32(hdr + 8, 0x00010000);
    put_le32(hdr + 12, HEADER_SIZE);
    put_le64(hdr + 24, my_lba);
    put_le64(hdr + 32, alternate_lba);
    put_le64(hdr + 40, 2 + entries_blocks);
    put_le64(hdr + 48, o->last_usable ? o->last_usable
                                      : backup_entries_lba() - 1);
    memset(hdr + 56, 0x11, 16);
    put_le64(hdr + 72, entries_lba);
    put_le32(hdr + 80, num_entries);
    put_le32(hdr + 84, entry_size);
    put_le32(hdr + 88, crc32_calc(block(entries_lba),
                                  num_entries * entry_size));
    seal_header(hdr);
}

static void set_entry(uint32_t index, const char *name, uint64_t first_lba,
                      uint64_t last_lba)
{
    uint8_t *entry = primary_entry(index);

    memset(entry, 0, entry_size);
    memset(entry, 0x22, 16);
    memset(entry + 16, 0x33, 16);
    put_le64(entry + 32, first_lba);
    put_le64(entry + 40, last_lba);
    for (size_t i = 0; name[i]; i++) {
        entry[56 + 2 * i] = (uint8_t)name[i];
    }
}

/*
 * Build a disk with these partitions, and the same in the backup table:
 *   0  "hilt-boot"    blocks 10..11
 *   1  unused
 *   2  "platform-fw"  blocks 12..19
 *   3  LONG_NAME      block 20
 *   5  "ascalon-fw"   blocks 21..30, in the second block of entries
 */
static void build_disk(const struct gpt_opts *o)
{
    num_entries = o->num_entries ? o->num_entries : 8;
    entry_size = o->entry_size ? o->entry_size : 128;
    entries_blocks = ((uint64_t)num_entries * entry_size + BLOCK_SIZE - 1) /
                     BLOCK_SIZE;

    memset(disk_data, 0, sizeof(disk_data));
    disk.blocks = DISK_BLOCKS;
    disk.fail_lba = UINT64_MAX;
    dev = (struct block_dev){
        .ctx = &disk,
        .block_size = BLOCK_SIZE,
        .blocks = DISK_BLOCKS,
        .read = ram_read,
    };

    set_entry(0, "hilt-boot", 10, 11);
    set_entry(2, "platform-fw", 12, 19);
    set_entry(3, LONG_NAME, 20, 20);
    if (num_entries > 5) {
        set_entry(5, "ascalon-fw", 21, 30);
    }
    memcpy(block(backup_entries_lba()), block(2), num_entries * entry_size);

    write_header(1, DISK_BLOCKS - 1, 2, o);
    write_header(DISK_BLOCKS - 1, 1, backup_entries_lba(), o);
}

static void check_partition(const struct gpt_partition *part, uint32_t index,
                            uint64_t first_lba, uint64_t blocks)
{
    CHECK(part->index == index);
    CHECK(part->first_lba == first_lba);
    CHECK(part->blocks == blocks);
}

static void test_gpt_lookup(void)
{
    struct gpt_opts o = {0};
    struct gpt_partition part;
    struct gpt gpt;

    build_disk(&o);
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(!gpt.backup);
    CHECK(gpt.num_entries == 8);

    /* By position */
    CHECK(gpt_partition(&gpt, 0, &part) == 0);
    check_partition(&part, 0, 10, 2);
    CHECK(gpt_partition(&gpt, 2, &part) == 0);
    check_partition(&part, 2, 12, 8);
    CHECK(gpt_partition(&gpt, 5, &part) == 0);
    check_partition(&part, 5, 21, 10);
    CHECK(gpt_partition(&gpt, 1, &part) == -ENOENT);
    CHECK(gpt_partition(&gpt, 7, &part) == -ENOENT);
    CHECK(gpt_partition(&gpt, 8, &part) == -ENOENT);
    CHECK(gpt_partition(&gpt, UINT32_MAX, &part) == -ENOENT);

    /* The first one */
    CHECK(gpt_first_partition(&gpt, &part) == 0);
    check_partition(&part, 0, 10, 2);

    /* By name */
    CHECK(gpt_find_partition(&gpt, "hilt-boot", &part) == 0);
    check_partition(&part, 0, 10, 2);
    CHECK(gpt_find_partition(&gpt, "platform-fw", &part) == 0);
    check_partition(&part, 2, 12, 8);
    CHECK(gpt_find_partition(&gpt, "ascalon-fw", &part) == 0);
    check_partition(&part, 5, 21, 10);
    CHECK(gpt_find_partition(&gpt, LONG_NAME, &part) == 0);
    check_partition(&part, 3, 20, 1);

    /* Only the whole name matches, and unused entries have no name. */
    CHECK(gpt_find_partition(&gpt, "platform", &part) == -ENOENT);
    CHECK(gpt_find_partition(&gpt, "platform-fw2", &part) == -ENOENT);
    CHECK(gpt_find_partition(&gpt, "Platform-fw", &part) == -ENOENT);
    CHECK(gpt_find_partition(&gpt, LONG_NAME "0", &part) == -ENOENT);
    CHECK(gpt_find_partition(&gpt, "", &part) == -ENOENT);

    CHECK(gpt_open(NULL, &dev) == -EINVAL);
    CHECK(gpt_open(&gpt, NULL) == -EINVAL);
    CHECK(gpt_partition(&gpt, 0, NULL) == -EINVAL);
    CHECK(gpt_find_partition(&gpt, NULL, &part) == -EINVAL);
    CHECK(gpt_find_partition(&gpt, "hilt-boot", NULL) == -EINVAL);
    CHECK(gpt_first_partition(NULL, &part) == -EINVAL);
    CHECK(gpt_first_partition(&gpt, NULL) == -EINVAL);
}

/* The first partition is the first entry in use, wherever that is. */
static void test_gpt_first(void)
{
    struct gpt_opts o = {0};
    struct gpt_partition part;
    struct gpt gpt;

    /* Entries 0 and 1 unused */
    build_disk(&o);
    memset(primary_entry(0), 0, entry_size);
    seal_entries();
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(!gpt.backup);
    CHECK(gpt_first_partition(&gpt, &part) == 0);
    check_partition(&part, 2, 12, 8);

    /* The only one is in the second block of entries */
    build_disk(&o);
    memset(primary_entry(0), 0, 4 * entry_size);
    seal_entries();
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(gpt_first_partition(&gpt, &part) == 0);
    check_partition(&part, 5, 21, 10);

    /* That block cannot be read */
    disk.fail_lba = 3;
    CHECK(gpt_first_partition(&gpt, &part) == -EIO);
    disk.fail_lba = UINT64_MAX;

    /* No partitions at all */
    build_disk(&o);
    memset(primary_entry(0), 0, num_entries * entry_size);
    seal_entries();
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(gpt_first_partition(&gpt, &part) == -ENOENT);

    /* A first partition that is not usable is not skipped. */
    build_disk(&o);
    set_entry(0, "backwards", 11, 10);
    seal_entries();
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(gpt_first_partition(&gpt, &part) == -EBADMSG);
}

/* Names are UTF-16: one with a character outside ASCII cannot be asked for. */
static void test_gpt_names(void)
{
    struct gpt_opts o = {0};
    struct gpt_partition part;
    struct gpt gpt;

    build_disk(&o);
    primary_entry(2)[56 + 1] = 0x01; /* 'p' becomes U+0170 */
    seal_entries();
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(gpt_find_partition(&gpt, "platform-fw", &part) == -ENOENT);

    /* The first of two partitions with the same name is the one found. */
    build_disk(&o);
    set_entry(1, "ascalon-fw", 31, 31);
    seal_entries();
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(gpt_find_partition(&gpt, "ascalon-fw", &part) == 0);
    check_partition(&part, 1, 31, 1);
}

static void test_gpt_entry_sizes(void)
{
    struct gpt_opts o = { .entry_size = 256 };
    struct gpt_partition part;
    struct gpt gpt;

    build_disk(&o);
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(gpt.entry_size == 256);
    CHECK(gpt_find_partition(&gpt, "ascalon-fw", &part) == 0);
    check_partition(&part, 5, 21, 10);
    CHECK(gpt_partition(&gpt, 2, &part) == 0);
    check_partition(&part, 2, 12, 8);

    /* A table that does not fill its last block of entries. */
    o = (struct gpt_opts){ .num_entries = 5 };
    build_disk(&o);
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(gpt_partition(&gpt, 4, &part) == -ENOENT);
    CHECK(gpt_partition(&gpt, 5, &part) == -ENOENT);
    CHECK(gpt_find_partition(&gpt, LONG_NAME, &part) == 0);
    CHECK(gpt_find_partition(&gpt, "ascalon-fw", &part) == -ENOENT);
}

/* A bad primary table falls back to the backup one. */
static void test_gpt_backup(void)
{
    struct gpt_opts o = {0};
    struct gpt_partition part;
    struct gpt gpt;

    /* Primary header overwritten */
    build_disk(&o);
    memset(primary_header(), 0, BLOCK_SIZE);
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(gpt.backup);
    CHECK(gpt.entries_lba == backup_entries_lba());
    CHECK(gpt_find_partition(&gpt, "ascalon-fw", &part) == 0);
    check_partition(&part, 5, 21, 10);
    CHECK(gpt_partition(&gpt, 0, &part) == 0);
    check_partition(&part, 0, 10, 2);

    /* A bit flipped in the primary header */
    build_disk(&o);
    primary_header()[40] ^= 1;
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(gpt.backup);

    /* A bit flipped in the primary entries: the backup ones are used */
    build_disk(&o);
    primary_entry(2)[32] ^= 4;
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(gpt.backup);
    CHECK(gpt_partition(&gpt, 2, &part) == 0);
    check_partition(&part, 2, 12, 8);

    /* Neither table is good */
    build_disk(&o);
    primary_header()[40] ^= 1;
    backup_header()[40] ^= 1;
    CHECK(gpt_open(&gpt, &dev) == -EBADMSG);

    build_disk(&o);
    primary_entry(0)[0] ^= 1;
    block(backup_entries_lba())[0] ^= 1;
    CHECK(gpt_open(&gpt, &dev) == -EBADMSG);

    /* A disk with no partition table at all */
    build_disk(&o);
    memset(disk_data, 0, sizeof(disk_data));
    CHECK(gpt_open(&gpt, &dev) == -EBADMSG);
    memset(disk_data, 0xff, sizeof(disk_data));
    CHECK(gpt_open(&gpt, &dev) == -EBADMSG);
}

/*
 * Open a disk whose primary header a test has changed and given a good CRC,
 * with no backup to fall back on.
 */
static int open_primary(struct gpt *gpt)
{
    seal_header(primary_header());
    memset(backup_header(), 0, BLOCK_SIZE);
    return gpt_open(gpt, &dev);
}

/* Headers with a good CRC that do not describe a table that can be used. */
static void test_gpt_rejects(void)
{
    struct gpt_opts o = {0};
    struct gpt gpt;

    build_disk(&o);
    CHECK(open_primary(&gpt) == 0);

    build_disk(&o);
    primary_header()[0] = 'e';
    CHECK(open_primary(&gpt) == -EBADMSG);

    /* Revision */
    build_disk(&o);
    put_le32(primary_header() + 8, 0x00020000);
    CHECK(open_primary(&gpt) == -EBADMSG);

    /* Header size: too small, and larger than the block */
    build_disk(&o);
    put_le32(primary_header() + 12, HEADER_SIZE - 1);
    CHECK(open_primary(&gpt) == -EBADMSG);
    build_disk(&o);
    put_le32(primary_header() + 12, BLOCK_SIZE + 1);
    CHECK(open_primary(&gpt) == -EBADMSG);
    build_disk(&o);
    put_le32(primary_header() + 12, UINT32_MAX);
    CHECK(open_primary(&gpt) == -EBADMSG);

    /* A header that says it belongs in another block */
    build_disk(&o);
    put_le64(primary_header() + 24, 2);
    CHECK(open_primary(&gpt) == -EBADMSG);

    /* Entry size: too small, not a power of two, larger than a block */
    build_disk(&o);
    put_le32(primary_header() + 84, 64);
    CHECK(open_primary(&gpt) == -EBADMSG);
    build_disk(&o);
    put_le32(primary_header() + 84, 192);
    CHECK(open_primary(&gpt) == -EBADMSG);
    build_disk(&o);
    put_le32(primary_header() + 84, 1024);
    CHECK(open_primary(&gpt) == -EBADMSG);

    /* Number of entries */
    build_disk(&o);
    put_le32(primary_header() + 80, 0);
    CHECK(open_primary(&gpt) == -EBADMSG);
    build_disk(&o);
    put_le32(primary_header() + 80, GPT_MAX_ENTRIES + 1);
    CHECK(open_primary(&gpt) == -EBADMSG);
    build_disk(&o);
    put_le32(primary_header() + 80, UINT32_MAX);
    CHECK(open_primary(&gpt) == -EBADMSG);

    /* Usable blocks: backwards, and past the end of the device */
    build_disk(&o);
    put_le64(primary_header() + 40, DISK_BLOCKS - 1);
    CHECK(open_primary(&gpt) == -EBADMSG);
    build_disk(&o);
    put_le64(primary_header() + 48, DISK_BLOCKS);
    CHECK(open_primary(&gpt) == -EBADMSG);

    /* Entries: over the header, and off the end of the device */
    build_disk(&o);
    put_le64(primary_header() + 72, 1);
    CHECK(open_primary(&gpt) == -EBADMSG);
    build_disk(&o);
    put_le64(primary_header() + 72, DISK_BLOCKS - 1);
    CHECK(open_primary(&gpt) == -EBADMSG);
    build_disk(&o);
    put_le64(primary_header() + 72, UINT64_MAX);
    CHECK(open_primary(&gpt) == -EBADMSG);

    /* The CRC covers the bytes of the header past the fields, when it has any */
    build_disk(&o);
    put_le32(primary_header() + 12, BLOCK_SIZE);
    put_le32(primary_header() + 16, 0);
    put_le32(primary_header() + 16, crc32_calc(primary_header(), BLOCK_SIZE));
    memset(backup_header(), 0, BLOCK_SIZE);
    CHECK(gpt_open(&gpt, &dev) == 0);
    primary_header()[BLOCK_SIZE - 1] ^= 1;
    CHECK(gpt_open(&gpt, &dev) == -EBADMSG);
}

/* Entries that are in a good table but do not describe a usable partition. */
static void test_gpt_bad_partitions(void)
{
    struct gpt_opts o = { .last_usable = 40 };
    struct gpt_partition part;
    struct gpt gpt;

    build_disk(&o);
    set_entry(0, "backwards", 11, 10);
    set_entry(1, "early", 2, 12);
    set_entry(2, "late", 40, 41);
    set_entry(3, "last", 40, 40);
    set_entry(4, "huge", 10, UINT64_MAX);
    seal_entries();
    CHECK(gpt_open(&gpt, &dev) == 0);
    CHECK(!gpt.backup);

    CHECK(gpt_partition(&gpt, 0, &part) == -EBADMSG);
    CHECK(gpt_find_partition(&gpt, "backwards", &part) == -EBADMSG);
    CHECK(gpt_find_partition(&gpt, "early", &part) == -EBADMSG);
    CHECK(gpt_find_partition(&gpt, "late", &part) == -EBADMSG);
    CHECK(gpt_find_partition(&gpt, "huge", &part) == -EBADMSG);
    CHECK(gpt_find_partition(&gpt, "last", &part) == 0);
    check_partition(&part, 3, 40, 1);
}

static void test_gpt_device(void)
{
    struct gpt_opts o = {0};
    struct gpt_partition part;
    struct gpt gpt;

    /* A read error is not taken for a bad table. */
    build_disk(&o);
    disk.fail_lba = 1;
    CHECK(gpt_open(&gpt, &dev) == -EIO);
    disk.fail_lba = 3;
    CHECK(gpt_open(&gpt, &dev) == -EIO);

    disk.fail_lba = UINT64_MAX;
    CHECK(gpt_open(&gpt, &dev) == 0);
    disk.fail_lba = 3;
    CHECK(gpt_partition(&gpt, 0, &part) == 0);
    CHECK(gpt_partition(&gpt, 5, &part) == -EIO);
    CHECK(gpt_find_partition(&gpt, "hilt-boot", &part) == 0);
    CHECK(gpt_find_partition(&gpt, "ascalon-fw", &part) == -EIO);

    /* The backup header is looked for in the last block of the device. */
    build_disk(&o);
    memset(primary_header(), 0, BLOCK_SIZE);
    dev.blocks = DISK_BLOCKS - 1;
    CHECK(gpt_open(&gpt, &dev) == -EBADMSG);

    /* A device that is too small for the partitions the table describes. */
    build_disk(&o);
    dev.blocks = 20;
    CHECK(gpt_open(&gpt, &dev) == -EBADMSG);
    dev.blocks = 2;
    CHECK(gpt_open(&gpt, &dev) == -EBADMSG);
    dev.blocks = 0;
    CHECK(gpt_open(&gpt, &dev) == -EBADMSG);

    build_disk(&o);
    dev.block_size = 4096;
    CHECK(gpt_open(&gpt, &dev) == -ENOTSUP);
}

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *data;
    long len;

    if (!f) {
        perror(path);
        exit(EXIT_FAILURE);
    }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = malloc((size_t)len);
    if (!data || fread(data, 1, (size_t)len, f) != (size_t)len) {
        fprintf(stderr, "%s: read failed\n", path);
        exit(EXIT_FAILURE);
    }
    fclose(f);
    *size = (size_t)len;
    return data;
}

static uint64_t size_in_blocks(uint64_t bytes)
{
    return (bytes + BLOCK_SIZE - 1) / BLOCK_SIZE;
}

/* An SD card image from tools/mksd.py has the layout the firmware looks for. */
static void test_gpt_mksd(const char *sd_path, const char *simg_path)
{
    struct ram_disk sd = { .fail_lba = UINT64_MAX };
    struct gpt_partition part, hilt;
    size_t sd_size, simg_size;
    uint64_t end;
    uint8_t *simg, *loaded;
    uint8_t bounce[BLOCK_SIZE];
    struct block_dev sd_dev;
    struct gpt gpt;

    sd.data = read_file(sd_path, &sd_size);
    sd.blocks = sd_size / BLOCK_SIZE;
    simg = read_file(simg_path, &simg_size);
    sd_dev = (struct block_dev){
        .ctx = &sd,
        .block_size = BLOCK_SIZE,
        .blocks = sd.blocks,
        .bounce = bounce,
        .read = ram_read,
    };

    CHECK(sd_size % BLOCK_SIZE == 0);
    CHECK(gpt_open(&gpt, &sd_dev) == 0);
    CHECK(!gpt.backup);

    /* The HILT boot stage is in the first partition, for the mask ROM. */
    CHECK(gpt_first_partition(&gpt, &hilt) == 0);
    CHECK(hilt.blocks == size_in_blocks(HILT_BOOT_MAX_SIZE));
    CHECK(gpt_find_partition(&gpt, HILT_BOOT_SD_PARTITION, &part) == 0);
    check_partition(&part, 0, hilt.first_lba, hilt.blocks);

    CHECK(simg_size <= hilt.blocks * BLOCK_SIZE);
    loaded = malloc(simg_size);
    CHECK(loaded != NULL);
    CHECK(block_read(&sd_dev, hilt.first_lba * BLOCK_SIZE, loaded,
                     simg_size) == 0);
    CHECK(memcmp(loaded, simg, simg_size) == 0);

    /* Then the U-Boot environment, ahead of the FITs. */
    CHECK(gpt_find_partition(&gpt, U_BOOT_ENV_SD_PARTITION, &part) == 0);
    CHECK(part.index == 1);
    CHECK(part.blocks == size_in_blocks(U_BOOT_ENV_MAX_SIZE));
    CHECK(part.first_lba >= hilt.first_lba + hilt.blocks);
    end = part.first_lba + part.blocks;

    CHECK(gpt_find_partition(&gpt, PLATFORM_FW_SD_PARTITION, &part) == 0);
    CHECK(part.index == 2);
    CHECK(part.blocks == size_in_blocks(PLATFORM_FW_MAX_SIZE));
    CHECK(part.first_lba >= end);
    end = part.first_lba + part.blocks;

    CHECK(gpt_find_partition(&gpt, ASCALON_FW_SD_PARTITION, &part) == 0);
    CHECK(part.index == 3);
    CHECK(part.blocks == size_in_blocks(ASCALON_FW_MAX_SIZE));
    CHECK(part.first_lba >= end);

    CHECK(gpt_partition(&gpt, 4, &part) == -ENOENT);

    /* The backup table is good too, and says the same. */
    memset(sd.data + BLOCK_SIZE, 0, BLOCK_SIZE);
    CHECK(gpt_open(&gpt, &sd_dev) == 0);
    CHECK(gpt.backup);
    CHECK(gpt_find_partition(&gpt, HILT_BOOT_SD_PARTITION, &part) == 0);
    check_partition(&part, 0, hilt.first_lba, hilt.blocks);

    free(loaded);
    free(simg);
    free(sd.data);
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <sd.img> <hilt.simg>\n", argv[0]);
        return EXIT_FAILURE;
    }

    test_gpt_lookup();
    test_gpt_first();
    test_gpt_names();
    test_gpt_entry_sizes();
    test_gpt_backup();
    test_gpt_rejects();
    test_gpt_bad_partitions();
    test_gpt_device();
    test_gpt_mksd(argv[1], argv[2]);

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    printf("all checks passed\n");
    return EXIT_SUCCESS;
}
