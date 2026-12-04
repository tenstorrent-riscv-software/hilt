/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * A read only block device: what the boot media have in common.
 */

#ifndef __BLOCK_H__
#define __BLOCK_H__

#include <types.h>

struct block_dev {
    void *ctx;           /* passed to read */
    uint32_t block_size; /* bytes, a power of two; 1 if byte addressable */
    uint64_t blocks;     /* capacity in blocks */
    /*
     * block_size bytes that block_read() reads a block into when only part of
     * it is wanted. Not needed when block_size is 1.
     */
    uint8_t *bounce;
    /* Read count whole blocks starting at block lba. */
    int (*read)(void *ctx, uint64_t lba, void *buf, size_t count);
};

/*
 * Read count whole blocks starting at block lba. -ERANGE if they are not all
 * on the device.
 */
int block_read_blocks(const struct block_dev *dev, uint64_t lba, void *buf,
                      size_t count);

/*
 * Read len bytes starting offset bytes into the device. Neither has to be a
 * multiple of the block size. -ERANGE if they are not all on the device.
 */
int block_read(const struct block_dev *dev, uint64_t offset, void *buf,
               size_t len);

#endif /* __BLOCK_H__ */
