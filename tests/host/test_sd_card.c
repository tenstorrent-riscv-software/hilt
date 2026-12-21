/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Host-side unit tests for the SD memory card driver, against a fake host
 * controller with a high capacity card in its slot.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/sd_card.h"
#include "drivers/sdhci.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

#define CARD_BLOCKS 1024u       /* what a version 2.0 CSD with C_SIZE 0 gives */
#define CARD_RCA    0x12340000u /* relative card address, in bits 31:16 */
#define MAX_READS   16u
#define TEST_CLK_HZ 25000000u

#define CMD_SEND_IF_COND        8
#define CMD_SEND_RELATIVE_ADDR  3
#define CMD_SEND_CSD            9
#define CMD_READ_SINGLE_BLOCK   17
#define CMD_READ_MULTIPLE_BLOCK 18
#define ACMD_SD_SEND_OP_COND    41

#define OCR_CCS           0x40000000u /* card capacity status: high capacity */
#define OCR_POWER_UP_DONE 0x80000000u
#define CSD_VERSION_2     0x40000000u /* CSD_STRUCTURE, bits 127:126, in resp[0] */

/* A read command that the fake host controller was given. */
struct read_cmd {
    uint8_t index;
    uint32_t arg;
    uint16_t blocks;
};

static uint8_t card_data[CARD_BLOCKS * SD_BLOCK_SIZE];
static struct read_cmd reads[MAX_READS];
static unsigned int nreads;
static unsigned int fail_read; /* the read that fails, counting from 1; 0 for none */

int sdhci_send_cmd(const struct sdhci *host, struct sdhci_cmd *cmd)
{
    (void)host;
    memset(cmd->resp, 0, sizeof(cmd->resp));

    switch (cmd->index) {
    case CMD_SEND_IF_COND:
        /* Echo the voltage and the check pattern: a version 2.00 card. */
        cmd->resp[0] = cmd->arg & 0xfffu;
        return 0;
    case ACMD_SD_SEND_OP_COND:
        cmd->resp[0] = OCR_POWER_UP_DONE | OCR_CCS;
        return 0;
    case CMD_SEND_RELATIVE_ADDR:
        cmd->resp[0] = CARD_RCA;
        return 0;
    case CMD_SEND_CSD:
        cmd->resp[0] = CSD_VERSION_2;
        return 0;
    case CMD_READ_SINGLE_BLOCK:
    case CMD_READ_MULTIPLE_BLOCK:
        break;
    default:
        return 0;
    }

    if (nreads == MAX_READS) {
        return -ENOSPC;
    }
    reads[nreads].index = cmd->index;
    reads[nreads].arg = cmd->arg;
    reads[nreads].blocks = cmd->blocks;
    nreads++;
    if (nreads == fail_read) {
        return -EIO;
    }

    /* A high capacity card is addressed in blocks. */
    if (cmd->block_size != SD_BLOCK_SIZE || !cmd->blocks ||
        cmd->arg + cmd->blocks > CARD_BLOCKS) {
        return -EINVAL;
    }
    memcpy(cmd->data, card_data + (size_t)cmd->arg * SD_BLOCK_SIZE,
           (size_t)cmd->blocks * SD_BLOCK_SIZE);
    return 0;
}

int sdhci_set_clock(struct sdhci *host, uint32_t max_hz)
{
    host->clk_hz = max_hz;
    return 0;
}

int sdhci_set_bus_width(const struct sdhci *host, unsigned int width)
{
    (void)host;
    (void)width;
    return 0;
}

/* The fake card answers at once, so nothing has to wait. */
void udelay(uint64_t us)
{
    (void)us;
}

void timeout_start(uint64_t *timeout, uint64_t us)
{
    *timeout = us;
}

bool timeout_expired(const uint64_t *timeout)
{
    (void)timeout;
    return false;
}

static int init_card(struct sd_card *card, struct sdhci *host, uint16_t max_blocks)
{
    nreads = 0;
    fail_read = 0;
    return sd_card_init(card, host, TEST_CLK_HZ, max_blocks);
}

static void test_init(void)
{
    struct sdhci host = { 0 };
    struct sd_card card;

    CHECK(init_card(&card, &host, SD_CARD_MAX_BLOCKS_PER_CMD) == 0);
    CHECK(card.high_capacity);
    CHECK(card.blocks == CARD_BLOCKS);
    CHECK(card.rca == CARD_RCA);
    CHECK(card.max_blocks == SD_CARD_MAX_BLOCKS_PER_CMD);
    CHECK(host.clk_hz == TEST_CLK_HZ);
    CHECK(nreads == 0);

    CHECK(init_card(&card, &host, 0) == -EINVAL);
}

/*
 * Read count blocks from lba with at most max_blocks per command, and check
 * the data and that the read was split into the commands it should be.
 */
static void check_read(uint16_t max_blocks, uint32_t lba, uint32_t count)
{
    static uint8_t buf[CARD_BLOCKS * SD_BLOCK_SIZE];
    uint32_t want_reads = (count + max_blocks - 1) / max_blocks;
    struct sdhci host = { 0 };
    struct sd_card card;

    CHECK(init_card(&card, &host, max_blocks) == 0);
    memset(buf, 0, sizeof(buf));
    CHECK(sd_card_read_blocks(&card, lba, buf, count) == 0);
    CHECK(memcmp(buf, card_data + (size_t)lba * SD_BLOCK_SIZE,
                 (size_t)count * SD_BLOCK_SIZE) == 0);

    CHECK(nreads == want_reads);
    for (uint32_t i = 0; i < nreads && i < want_reads; i++) {
        uint32_t left = count - i * max_blocks;
        uint16_t n = left < max_blocks ? (uint16_t)left : max_blocks;

        CHECK(reads[i].index ==
              (n > 1 ? CMD_READ_MULTIPLE_BLOCK : CMD_READ_SINGLE_BLOCK));
        CHECK(reads[i].arg == lba + i * max_blocks);
        CHECK(reads[i].blocks == n);
    }
}

static void test_read_split(void)
{
    /* One command for the whole read, and CMD17 for a single block */
    check_read(SD_CARD_MAX_BLOCKS_PER_CMD, 10, 5);
    check_read(SD_CARD_MAX_BLOCKS_PER_CMD, 3, 1);
    /* A command of its own for every block */
    check_read(1, 10, 5);
    /* Two blocks at a time, and the last one on its own */
    check_read(2, 10, 5);
    check_read(4, 0, 8);
}

static void test_read_errors(void)
{
    static uint8_t buf[8 * SD_BLOCK_SIZE];
    struct sdhci host = { 0 };
    struct sd_card card;

    /* A failed command ends the read */
    CHECK(init_card(&card, &host, 1) == 0);
    fail_read = 3;
    CHECK(sd_card_read_blocks(&card, 0, buf, 5) == -EIO);
    CHECK(nreads == 3);

    /* Past the end of the card */
    CHECK(init_card(&card, &host, 1) == 0);
    CHECK(sd_card_read_blocks(&card, CARD_BLOCKS - 2, buf, 3) == -EINVAL);
    CHECK(nreads == 0);
}

int main(void)
{
    for (size_t i = 0; i < sizeof(card_data); i++) {
        /* A different pattern in every block */
        card_data[i] = (uint8_t)(i + i / SD_BLOCK_SIZE);
    }

    test_init();
    test_read_split();
    test_read_errors();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    printf("all checks passed\n");
    return EXIT_SUCCESS;
}
