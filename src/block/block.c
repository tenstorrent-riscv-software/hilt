/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 */

#include <errno.h>
#include <string.h>
#include "block/block.h"

static bool block_dev_valid(const struct block_dev *dev)
{
    return dev && dev->read && dev->block_size &&
           !(dev->block_size & (dev->block_size - 1));
}

int block_read_blocks(const struct block_dev *dev, uint64_t lba, void *buf,
                      size_t count)
{
    if (!block_dev_valid(dev) || !buf) {
        return -EINVAL;
    }
    if (lba > dev->blocks || count > dev->blocks - lba) {
        return -ERANGE;
    }
    if (!count) {
        return 0;
    }
    return dev->read(dev->ctx, lba, buf, count);
}

/* Read part of one block, by way of the bounce buffer. */
static int read_partial(const struct block_dev *dev, uint64_t lba, size_t skip,
                        void *buf, size_t len)
{
    int rc;

    if (!dev->bounce) {
        return -EINVAL;
    }
    rc = block_read_blocks(dev, lba, dev->bounce, 1);
    if (rc) {
        return rc;
    }
    memcpy(buf, dev->bounce + skip, len);
    return 0;
}

int block_read(const struct block_dev *dev, uint64_t offset, void *buf,
               size_t len)
{
    uint8_t *dest = buf;
    unsigned int shift;
    size_t head, blocks, n;
    uint64_t lba;
    int rc;

    if (!block_dev_valid(dev) || !buf) {
        return -EINVAL;
    }

    /* A shift, as a 64 bit division needs a library call on a 32 bit CPU. */
    shift = (unsigned int)__builtin_ctz(dev->block_size);
    lba = offset >> shift;
    head = (size_t)(offset & (dev->block_size - 1));

    /* A range that starts part way through a block. */
    if (head && len) {
        n = dev->block_size - head;
        if (n > len) {
            n = len;
        }
        rc = read_partial(dev, lba, head, dest, n);
        if (rc) {
            return rc;
        }
        dest += n;
        len -= n;
        lba++;
    }

    blocks = len >> shift;
    if (blocks) {
        rc = block_read_blocks(dev, lba, dest, blocks);
        if (rc) {
            return rc;
        }
        n = blocks << shift;
        dest += n;
        len -= n;
        lba += blocks;
    }

    /* A range that stops part way through a block. */
    if (len) {
        return read_partial(dev, lba, 0, dest, len);
    }
    return 0;
}
