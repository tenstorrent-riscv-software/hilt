/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 */

#include <errno.h>
#include <string.h>
#include <crc32.h>
#include "block/block.h"
#include "block/gpt.h"

/* GPT header, in the block after the protective MBR. Little endian. */
#define GPT_PRIMARY_LBA          1u
#define GPT_SIGNATURE            "EFI PART"
#define GPT_REVISION_1_0         0x00010000u
#define GPT_HDR_MIN_SIZE         92u

#define GPT_HDR_SIGNATURE        0   /* 8 bytes */
#define GPT_HDR_REVISION         8   /* u32 */
#define GPT_HDR_SIZE             12  /* u32 */
#define GPT_HDR_CRC              16  /* u32, of the header with this zeroed */
#define GPT_HDR_MY_LBA           24  /* u64 */
#define GPT_HDR_FIRST_USABLE     40  /* u64 */
#define GPT_HDR_LAST_USABLE      48  /* u64 */
#define GPT_HDR_ENTRIES_LBA      72  /* u64 */
#define GPT_HDR_NUM_ENTRIES      80  /* u32 */
#define GPT_HDR_ENTRY_SIZE       84  /* u32 */
#define GPT_HDR_ENTRIES_CRC      88  /* u32 */

/* Partition entry */
#define GPT_ENTRY_MIN_SIZE       128u
#define GPT_ENTRY_TYPE_GUID      0   /* 16 bytes, all zero if unused */
#define GPT_ENTRY_FIRST_LBA      32  /* u64 */
#define GPT_ENTRY_LAST_LBA       40  /* u64, inclusive */
#define GPT_ENTRY_NAME           56  /* UTF-16LE, NUL padded */
#define GPT_ENTRY_NAME_LEN       36  /* code units */
#define GPT_GUID_SIZE            16

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static uint64_t get_le64(const uint8_t *p)
{
    return (uint64_t)get_le32(p) | (uint64_t)get_le32(p + 4) << 32;
}

/* CRC the partition entries a block at a time, through the caller's buffer. */
static int entries_crc(const struct gpt *gpt, uint8_t *block, uint32_t *crc)
{
    size_t left = (size_t)gpt->num_entries * gpt->entry_size;
    uint64_t lba = gpt->entries_lba;
    uint32_t c = 0xffffffffu;
    size_t n;
    int rc;

    while (left) {
        rc = block_read_blocks(gpt->dev, lba++, block, 1);
        if (rc) {
            return rc;
        }
        n = left < GPT_BLOCK_SIZE ? left : GPT_BLOCK_SIZE;
        c = crc32_update(c, block, n);
        left -= n;
    }
    *crc = c ^ 0xffffffffu;
    return 0;
}

/*
 * Read the header in block lba and check it and the partition entries it
 * points to. -EBADMSG if they are not a valid table.
 */
static int read_table(struct gpt *gpt, const struct block_dev *dev, uint64_t lba)
{
    uint8_t block[GPT_BLOCK_SIZE];
    uint32_t hdr_size, hdr_crc, want_crc, crc;
    uint64_t entries_blocks;
    int rc;

    rc = block_read_blocks(dev, lba, block, 1);
    if (rc) {
        return rc;
    }

    if (memcmp(block + GPT_HDR_SIGNATURE, GPT_SIGNATURE, 8) != 0 ||
        get_le32(block + GPT_HDR_REVISION) != GPT_REVISION_1_0) {
        return -EBADMSG;
    }

    hdr_size = get_le32(block + GPT_HDR_SIZE);
    if (hdr_size < GPT_HDR_MIN_SIZE || hdr_size > GPT_BLOCK_SIZE) {
        return -EBADMSG;
    }
    hdr_crc = get_le32(block + GPT_HDR_CRC);
    memset(block + GPT_HDR_CRC, 0, 4);
    if (crc32_calc(block, hdr_size) != hdr_crc) {
        return -EBADMSG;
    }

    /* The header is intact. Now check that what it says makes sense. */
    if (get_le64(block + GPT_HDR_MY_LBA) != lba) {
        return -EBADMSG;
    }

    gpt->dev = dev;
    gpt->entries_lba = get_le64(block + GPT_HDR_ENTRIES_LBA);
    gpt->num_entries = get_le32(block + GPT_HDR_NUM_ENTRIES);
    gpt->entry_size = get_le32(block + GPT_HDR_ENTRY_SIZE);
    gpt->first_usable_lba = get_le64(block + GPT_HDR_FIRST_USABLE);
    gpt->last_usable_lba = get_le64(block + GPT_HDR_LAST_USABLE);
    want_crc = get_le32(block + GPT_HDR_ENTRIES_CRC);

    /* An entry is 128 << n bytes. One must not span two blocks. */
    if (gpt->entry_size < GPT_ENTRY_MIN_SIZE ||
        gpt->entry_size > GPT_BLOCK_SIZE ||
        (gpt->entry_size & (gpt->entry_size - 1))) {
        return -EBADMSG;
    }
    if (!gpt->num_entries || gpt->num_entries > GPT_MAX_ENTRIES) {
        return -EBADMSG;
    }
    if (gpt->first_usable_lba > gpt->last_usable_lba ||
        gpt->last_usable_lba >= dev->blocks) {
        return -EBADMSG;
    }

    /* The entries come after the protective MBR and the primary header. */
    entries_blocks = ((uint64_t)gpt->num_entries * gpt->entry_size +
                      GPT_BLOCK_SIZE - 1) / GPT_BLOCK_SIZE;
    if (gpt->entries_lba <= GPT_PRIMARY_LBA ||
        gpt->entries_lba > dev->blocks ||
        entries_blocks > dev->blocks - gpt->entries_lba) {
        return -EBADMSG;
    }

    rc = entries_crc(gpt, block, &crc);
    if (rc) {
        return rc;
    }
    return crc == want_crc ? 0 : -EBADMSG;
}

int gpt_open(struct gpt *gpt, const struct block_dev *dev)
{
    int rc;

    if (!gpt || !dev) {
        return -EINVAL;
    }
    if (dev->block_size != GPT_BLOCK_SIZE) {
        return -ENOTSUP;
    }
    /* Room for the protective MBR, a header and a block of entries. */
    if (dev->blocks < 3) {
        return -EBADMSG;
    }

    gpt->backup = false;
    rc = read_table(gpt, dev, GPT_PRIMARY_LBA);
    if (rc != -EBADMSG) {
        return rc;
    }

    /* The backup header is in the last block of the device. */
    gpt->backup = true;
    return read_table(gpt, dev, dev->blocks - 1);
}

static bool entry_used(const uint8_t *entry)
{
    for (size_t i = 0; i < GPT_GUID_SIZE; i++) {
        if (entry[GPT_ENTRY_TYPE_GUID + i]) {
            return true;
        }
    }
    return false;
}

static bool entry_name_is(const uint8_t *entry, const char *name)
{
    const uint8_t *unit = entry + GPT_ENTRY_NAME;
    size_t len = strlen(name);

    if (len > GPT_ENTRY_NAME_LEN) {
        return false;
    }
    for (size_t i = 0; i < len; i++, unit += 2) {
        if (unit[0] != (uint8_t)name[i] || unit[1]) {
            return false;
        }
    }
    /* A name shorter than the field ends at a NUL. */
    return len == GPT_ENTRY_NAME_LEN || (!unit[0] && !unit[1]);
}

static int entry_to_partition(const struct gpt *gpt, const uint8_t *entry,
                              uint32_t index, struct gpt_partition *part)
{
    uint64_t first = get_le64(entry + GPT_ENTRY_FIRST_LBA);
    uint64_t last = get_le64(entry + GPT_ENTRY_LAST_LBA);

    if (first > last || first < gpt->first_usable_lba ||
        last > gpt->last_usable_lba) {
        return -EBADMSG;
    }
    part->index = index;
    part->first_lba = first;
    part->blocks = last - first + 1;
    return 0;
}

/* Read the block of partition entries that holds entry index. */
static int read_entries(const struct gpt *gpt, uint32_t index, uint8_t *block)
{
    uint32_t per_block = GPT_BLOCK_SIZE / gpt->entry_size;

    return block_read_blocks(gpt->dev, gpt->entries_lba + index / per_block,
                             block, 1);
}

static const uint8_t *entry_in_block(const struct gpt *gpt, uint32_t index,
                                     const uint8_t *block)
{
    uint32_t per_block = GPT_BLOCK_SIZE / gpt->entry_size;

    return block + (index % per_block) * gpt->entry_size;
}

int gpt_partition(const struct gpt *gpt, uint32_t index,
                  struct gpt_partition *part)
{
    uint8_t block[GPT_BLOCK_SIZE];
    const uint8_t *entry;
    int rc;

    if (!gpt || !gpt->dev || !part) {
        return -EINVAL;
    }
    if (index >= gpt->num_entries) {
        return -ENOENT;
    }

    rc = read_entries(gpt, index, block);
    if (rc) {
        return rc;
    }
    entry = entry_in_block(gpt, index, block);
    if (!entry_used(entry)) {
        return -ENOENT;
    }
    return entry_to_partition(gpt, entry, index, part);
}

/* Look up the first used entry, with this name if one is given. */
static int find_entry(const struct gpt *gpt, const char *name,
                      struct gpt_partition *part)
{
    uint8_t block[GPT_BLOCK_SIZE];
    const uint8_t *entry;
    int rc;

    for (uint32_t i = 0; i < gpt->num_entries; i++) {
        entry = entry_in_block(gpt, i, block);
        if (entry == block) {
            /* The first entry of the next block of them. */
            rc = read_entries(gpt, i, block);
            if (rc) {
                return rc;
            }
        }
        if (entry_used(entry) && (!name || entry_name_is(entry, name))) {
            return entry_to_partition(gpt, entry, i, part);
        }
    }
    return -ENOENT;
}

int gpt_first_partition(const struct gpt *gpt, struct gpt_partition *part)
{
    if (!gpt || !gpt->dev || !part) {
        return -EINVAL;
    }
    return find_entry(gpt, NULL, part);
}

int gpt_find_partition(const struct gpt *gpt, const char *name,
                       struct gpt_partition *part)
{
    if (!gpt || !gpt->dev || !name || !part) {
        return -EINVAL;
    }
    return find_entry(gpt, name, part);
}
