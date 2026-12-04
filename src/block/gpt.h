/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * GUID Partition Table parser, enough to find a partition to read from.
 */

#ifndef __GPT_H__
#define __GPT_H__

#include <types.h>

struct block_dev;

/* The only block size supported. */
#define GPT_BLOCK_SIZE  512u

/*
 * Limit on the number of partition entries, which bounds the time spent on
 * checking the CRC of the table. Tables normally have 128.
 */
#define GPT_MAX_ENTRIES 1024u

/* A partition table that passed the checks of gpt_open(). */
struct gpt {
    const struct block_dev *dev;
    uint64_t entries_lba;      /* first block of the partition entries */
    uint32_t num_entries;
    uint32_t entry_size;       /* bytes */
    uint64_t first_usable_lba; /* partitions are in [first, last] */
    uint64_t last_usable_lba;
    bool backup;               /* the primary table was bad, this is the backup */
};

struct gpt_partition {
    uint32_t index;     /* position in the partition entries, from 0 */
    uint64_t first_lba;
    uint64_t blocks;
};

/*
 * Read and check the partition table of a device. The backup table at the end
 * of the device is used if the primary one is not valid.
 *
 * -ENOTSUP if the block size of the device is not GPT_BLOCK_SIZE, -EBADMSG if
 * neither table is valid, or the error from reading the device.
 */
int gpt_open(struct gpt *gpt, const struct block_dev *dev);

/*
 * Look up a partition by its position in the partition entries. -ENOENT if
 * that entry is unused or there is no such entry, -EBADMSG if the partition is
 * outside the usable blocks.
 */
int gpt_partition(const struct gpt *gpt, uint32_t index,
                  struct gpt_partition *part);

/*
 * Look up the first partition there is: the one in the first entry that is in
 * use. -ENOENT if no entry is, -EBADMSG if the partition is outside the usable
 * blocks.
 */
int gpt_first_partition(const struct gpt *gpt, struct gpt_partition *part);

/*
 * Look up the first partition with this name. Names are compared exactly, and
 * only ASCII names can match. -ENOENT if there is none.
 */
int gpt_find_partition(const struct gpt *gpt, const char *name,
                       struct gpt_partition *part);

#endif /* __GPT_H__ */
