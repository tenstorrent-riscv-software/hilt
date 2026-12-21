/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * SD memory card, read only. Follows the card initialization and
 * identification flow of the SD physical layer specification.
 */

#include <drivers/sd_card.h>
#include <drivers/sdhci.h>
#include <errno.h>
#include <timer.h>
#include <types.h>
#include <util.h>

#define SD_CMD_GO_IDLE_STATE       0
#define SD_CMD_ALL_SEND_CID        2
#define SD_CMD_SEND_RELATIVE_ADDR  3
#define SD_CMD_SELECT_CARD         7
#define SD_CMD_SEND_IF_COND        8
#define SD_CMD_SEND_CSD            9
#define SD_CMD_SET_BLOCKLEN        16
#define SD_CMD_READ_SINGLE_BLOCK   17
#define SD_CMD_READ_MULTIPLE_BLOCK 18
#define SD_CMD_APP_CMD             55
#define SD_ACMD_SET_BUS_WIDTH      6
#define SD_ACMD_SD_SEND_OP_COND    41

/* CMD8: 2.7-3.6V supply and a pattern for the card to echo back */
#define SD_IF_COND_VHS_3V3       BIT(8)
#define SD_IF_COND_CHECK_PATTERN 0xaaU
#define SD_IF_COND_MASK          0xfffU

#define SD_OCR_VDD_3V2_3V4   (3U << 20)
#define SD_OCR_CCS           BIT(30) /* card capacity status */
#define SD_OCR_HCS           BIT(30) /* host supports high capacity */
#define SD_OCR_POWER_UP_DONE BIT(31)

#define SD_BUS_WIDTH_4BIT 2U

/* The clock to identify a card at, before it is known what it supports. */
#define SD_IDENT_CLK_HZ 400000U
/* The specification gives a card 1s to power up. */
#define SD_POWER_UP_TIMEOUT_US 1000000
#define SD_POWER_UP_POLL_US    1000
/* The SD clock has to run for 74 cycles before the first command. */
#define SD_POWER_UP_CLOCK_US 1000

static int sd_cmd(const struct sd_card *card, uint8_t index, uint32_t arg,
                  enum sdhci_resp resp_type, uint32_t *resp)
{
    struct sdhci_cmd cmd = {
        .index = index,
        .arg = arg,
        .resp_type = resp_type,
    };
    int rc;

    rc = sdhci_send_cmd(card->host, &cmd);
    if (!rc && resp) {
        for (unsigned int i = 0; i < 4; i++) {
            resp[i] = cmd.resp[i];
        }
    }
    return rc;
}

/* An application command is a CMD55 followed by the command itself. */
static int sd_acmd(const struct sd_card *card, uint8_t index, uint32_t arg,
                   enum sdhci_resp resp_type, uint32_t *resp)
{
    int rc;

    rc = sd_cmd(card, SD_CMD_APP_CMD, card->rca, SDHCI_RESP_R1, NULL);
    if (rc) {
        return rc;
    }
    return sd_cmd(card, index, arg, resp_type, resp);
}

/*
 * Extract a field of a 136-bit response. start is the bit number the SD
 * specification gives for the lowest bit of the field.
 */
static uint32_t sd_resp_bits(const uint32_t *resp, unsigned int start, unsigned int len)
{
    unsigned int word = 3 - start / 32;
    unsigned int shift = start % 32;
    uint32_t val = resp[word] >> shift;

    if (shift + len > 32) {
        val |= resp[word - 1] << (32 - shift);
    }
    if (len < 32) {
        val &= BIT(len) - 1;
    }
    return val;
}

/* Capacity of the card in SD_BLOCK_SIZE blocks, from its CSD register. */
static int sd_csd_blocks(const uint32_t *csd, uint64_t *blocks)
{
    switch (sd_resp_bits(csd, 126, 2)) {
    case 0: {
        /* Version 1.0, standard capacity */
        uint32_t c_size = sd_resp_bits(csd, 62, 12);
        uint32_t c_size_mult = sd_resp_bits(csd, 47, 3);
        uint32_t read_bl_len = sd_resp_bits(csd, 80, 4);

        if (read_bl_len < 9) {
            return -ENODEV;
        }
        *blocks = (uint64_t)(c_size + 1) << (c_size_mult + 2 + read_bl_len - 9);
        return 0;
    }
    case 1:
        /* Version 2.0, high and extended capacity: C_SIZE in units of 512 KiB */
        *blocks = (uint64_t)(sd_resp_bits(csd, 48, 22) + 1) << 10;
        return 0;
    default:
        return -ENODEV;
    }
}

/* Take the card from idle to ready, and find out how it is addressed. */
static int sd_power_up(struct sd_card *card)
{
    uint32_t ocr_arg = SD_OCR_VDD_3V2_3V4;
    uint32_t resp[4];
    uint64_t timeout;
    int rc;

    rc = sd_cmd(card, SD_CMD_GO_IDLE_STATE, 0, SDHCI_RESP_NONE, NULL);
    if (rc) {
        return rc;
    }

    /*
     * Only cards of version 2.00 and later of the specification answer CMD8,
     * and only those can be high capacity.
     */
    rc = sd_cmd(card, SD_CMD_SEND_IF_COND, SD_IF_COND_VHS_3V3 | SD_IF_COND_CHECK_PATTERN,
                SDHCI_RESP_R7, resp);
    if (!rc) {
        if ((resp[0] & SD_IF_COND_MASK) !=
            (SD_IF_COND_VHS_3V3 | SD_IF_COND_CHECK_PATTERN)) {
            return -ENODEV;
        }
        ocr_arg |= SD_OCR_HCS;
    } else if (rc != -ETIMEDOUT) {
        return rc;
    }

    timeout_start(&timeout, SD_POWER_UP_TIMEOUT_US);
    for (;;) {
        rc = sd_acmd(card, SD_ACMD_SD_SEND_OP_COND, ocr_arg, SDHCI_RESP_R3, resp);
        if (rc) {
            /* Nothing in the slot, or not an SD memory card. */
            return rc == -ETIMEDOUT ? -ENODEV : rc;
        }
        if (resp[0] & SD_OCR_POWER_UP_DONE) {
            break;
        }
        if (timeout_expired(&timeout)) {
            return -ETIMEDOUT;
        }
        udelay(SD_POWER_UP_POLL_US);
    }

    card->high_capacity = (resp[0] & SD_OCR_CCS) != 0;
    return 0;
}

int sd_card_init(struct sd_card *card, struct sdhci *host, uint32_t max_clk_hz,
                 uint16_t max_blocks)
{
    uint32_t resp[4];
    int rc;

    if (!max_blocks) {
        return -EINVAL;
    }

    card->host = host;
    card->rca = 0;
    card->high_capacity = false;
    card->blocks = 0;
    card->max_blocks = max_blocks;

    rc = sdhci_set_bus_width(host, 1);
    if (rc) {
        return rc;
    }
    rc = sdhci_set_clock(host, SD_IDENT_CLK_HZ);
    if (rc) {
        return rc;
    }
    udelay(SD_POWER_UP_CLOCK_US);

    rc = sd_power_up(card);
    if (rc) {
        return rc;
    }

    rc = sd_cmd(card, SD_CMD_ALL_SEND_CID, 0, SDHCI_RESP_R2, NULL);
    if (rc) {
        return rc;
    }
    rc = sd_cmd(card, SD_CMD_SEND_RELATIVE_ADDR, 0, SDHCI_RESP_R6, resp);
    if (rc) {
        return rc;
    }
    card->rca = resp[0] & 0xffff0000U;

    rc = sd_cmd(card, SD_CMD_SEND_CSD, card->rca, SDHCI_RESP_R2, resp);
    if (rc) {
        return rc;
    }
    rc = sd_csd_blocks(resp, &card->blocks);
    if (rc) {
        return rc;
    }

    rc = sd_cmd(card, SD_CMD_SELECT_CARD, card->rca, SDHCI_RESP_R1B, NULL);
    if (rc) {
        return rc;
    }

    /* The card is out of identification and can be clocked faster. */
    rc = sdhci_set_clock(host, max_clk_hz);
    if (rc) {
        return rc;
    }

    rc = sd_acmd(card, SD_ACMD_SET_BUS_WIDTH, SD_BUS_WIDTH_4BIT, SDHCI_RESP_R1, NULL);
    if (rc) {
        return rc;
    }
    rc = sdhci_set_bus_width(host, 4);
    if (rc) {
        return rc;
    }

    /* A high capacity card always has 512 byte blocks. */
    if (!card->high_capacity) {
        rc = sd_cmd(card, SD_CMD_SET_BLOCKLEN, SD_BLOCK_SIZE, SDHCI_RESP_R1, NULL);
        if (rc) {
            return rc;
        }
    }
    return 0;
}

int sd_card_read_blocks(const struct sd_card *card, uint64_t lba, void *buf, size_t count)
{
    uint8_t *dest = buf;

    if (count > card->blocks || lba > card->blocks - count) {
        return -EINVAL;
    }

    while (count) {
        size_t n = count > card->max_blocks ? card->max_blocks : count;
        struct sdhci_cmd cmd = {
            .index = n > 1 ? SD_CMD_READ_MULTIPLE_BLOCK : SD_CMD_READ_SINGLE_BLOCK,
            .resp_type = SDHCI_RESP_R1,
            /* A standard capacity card is addressed in bytes. */
            .arg = (uint32_t)(card->high_capacity ? lba : lba * SD_BLOCK_SIZE),
            .data = dest,
            .block_size = SD_BLOCK_SIZE,
            .blocks = (uint16_t)n,
        };
        int rc;

        rc = sdhci_send_cmd(card->host, &cmd);
        if (rc) {
            return rc;
        }

        dest += n * SD_BLOCK_SIZE;
        lba += n;
        count -= n;
    }
    return 0;
}
