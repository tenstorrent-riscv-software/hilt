/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 */

#ifndef __DRIVERS_SD_CARD_H__
#define __DRIVERS_SD_CARD_H__

#include <types.h>

struct sdhci;

#define SD_BLOCK_SIZE 512u

/* The block count register of the host controller is 16 bits wide. */
#define SD_CARD_MAX_BLOCKS_PER_CMD 0xffffu

struct sd_card {
    struct sdhci *host;
    uint32_t rca;        /* relative card address, in bits 31:16 */
    bool high_capacity;  /* SDHC or SDXC: addressed in blocks, not bytes */
    uint64_t blocks;     /* capacity in SD_BLOCK_SIZE blocks */
    uint16_t max_blocks; /* the most blocks one read command asks for */
};

/*
 * Identify the card in the slot of an initialized host controller and get it
 * ready to read from: selected, with a 4 bit bus and the SD clock at up to
 * max_clk_hz. -ENODEV if no SD memory card answers.
 *
 * A read command asks for at most max_blocks blocks, 1 to
 * SD_CARD_MAX_BLOCKS_PER_CMD. With 1, every block is read with a command of
 * its own (CMD17), for a host controller that cannot be trusted with multiple
 * block reads (CMD18).
 */
int sd_card_init(struct sd_card *card, struct sdhci *host, uint32_t max_clk_hz,
                 uint16_t max_blocks);

/* Read count blocks starting at block lba. */
int sd_card_read_blocks(const struct sd_card *card, uint64_t lba, void *buf,
                        size_t count);

#endif /* __DRIVERS_SD_CARD_H__ */
