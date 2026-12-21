/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * SD Host Controller Interface, version 3.00 and later. Polled, with the data
 * moved through the buffer data port: no interrupts and no DMA.
 */

#include <cpu.h>
#include <drivers/sdhci.h>
#include <errno.h>
#include <mmio.h>
#include <string.h>
#include <timer.h>
#include <types.h>
#include <util.h>

#define SDHCI_BLOCK_SIZE      0x04u /* 16 bit */
#define SDHCI_BLOCK_COUNT     0x06u /* 16 bit */
#define SDHCI_ARGUMENT        0x08u
#define SDHCI_TRANSFER_MODE   0x0cu /* 16 bit */
#define SDHCI_COMMAND         0x0eu /* 16 bit */
#define SDHCI_RESPONSE        0x10u /* four 32 bit registers */
#define SDHCI_BUFFER          0x20u /* buffer data port */
#define SDHCI_PRESENT_STATE   0x24u
#define SDHCI_HOST_CONTROL    0x28u /* 8 bit */
#define SDHCI_POWER_CONTROL   0x29u /* 8 bit */
#define SDHCI_CLOCK_CONTROL   0x2cu /* 16 bit */
#define SDHCI_TIMEOUT_CONTROL 0x2eu /* 8 bit */
#define SDHCI_SOFTWARE_RESET  0x2fu /* 8 bit */
#define SDHCI_INT_STATUS      0x30u /* normal in 15:0, error in 31:16 */
#define SDHCI_INT_ENABLE      0x34u /* which events set a status bit */
#define SDHCI_SIGNAL_ENABLE   0x38u /* which status bits raise the interrupt */
#define SDHCI_HOST_VERSION    0xfeu /* 16 bit */

/* The PHY of the Synopsys DesignWare controller, in its vendor area */
#define SDHCI_PHY_CNFG         0x300u
#define SDHCI_PHY_CMDPAD_CNFG  0x304u /* 16 bit */
#define SDHCI_PHY_DATPAD_CNFG  0x306u /* 16 bit */
#define SDHCI_PHY_CLKPAD_CNFG  0x308u /* 16 bit */
#define SDHCI_PHY_STBPAD_CNFG  0x30au /* 16 bit */
#define SDHCI_PHY_RSTNPAD_CNFG 0x30cu /* 16 bit */
#define SDHCI_PHY_SDCLKDL_CNFG 0x31du /* 8 bit, clock delay line */
#define SDHCI_PHY_SDCLKDL_DC   0x31eu /* 8 bit, clock delay line delay code */
#define SDHCI_PHY_DLL_CTRL     0x324u /* 8 bit */
#define SDHCI_PHY_DLL_CNFG2    0x326u /* 8 bit */

#define SDHCI_PHY_CNFG_RSTN   BIT(0)       /* 1: the PHY is out of reset */
#define SDHCI_PHY_CNFG_PAD_SP (0xcU << 16) /* PMOS TX drive strength */
#define SDHCI_PHY_CNFG_PAD_SN (0xcU << 20) /* NMOS TX drive strength */

#define SDHCI_PHY_PAD_RXSEL_3V3         0x2U
#define SDHCI_PHY_PAD_WEAKPULL_PULLUP   (0x1U << 3)
#define SDHCI_PHY_PAD_WEAKPULL_PULLDOWN (0x2U << 3)
#define SDHCI_PHY_PAD_TXSLEW_CTRL_P     (0x3U << 5)
#define SDHCI_PHY_PAD_TXSLEW_CTRL_N     (0x3U << 9)

#define SDHCI_PHY_SDCLKDL_CNFG_UPDATE BIT(4)
#define SDHCI_PHY_SDCLKDL_DC_DEFAULT  0x32U
#define SDHCI_PHY_DLL_CNFG2_JUMPSTEP  0xaU
#define SDHCI_PHY_DLL_CTRL_ENABLE     BIT(0)

#define SDHCI_TRANSFER_MODE_BLOCK_COUNT BIT(1)
#define SDHCI_TRANSFER_MODE_AUTO_CMD12  BIT(2)
#define SDHCI_TRANSFER_MODE_READ        BIT(4)
#define SDHCI_TRANSFER_MODE_MULTI       BIT(5)

#define SDHCI_COMMAND_RESP_NONE    (0U << 0)
#define SDHCI_COMMAND_RESP_136     BIT(0)
#define SDHCI_COMMAND_RESP_48      (2U << 0)
#define SDHCI_COMMAND_RESP_48_BUSY (3U << 0)
#define SDHCI_COMMAND_CRC_CHECK    BIT(3)
#define SDHCI_COMMAND_INDEX_CHECK  BIT(4)
#define SDHCI_COMMAND_DATA         BIT(5)
#define SDHCI_COMMAND_INDEX(i)     ((uint32_t)(i) << 8)

#define SDHCI_PRESENT_STATE_CMD_INHIBIT BIT(0)
#define SDHCI_PRESENT_STATE_DAT_INHIBIT BIT(1)

#define SDHCI_HOST_CONTROL_4BIT BIT(1)

#define SDHCI_POWER_CONTROL_ON  BIT(0)
#define SDHCI_POWER_CONTROL_3V3 (7U << 1)

#define SDHCI_CLOCK_CONTROL_INT_EN     BIT(0) /* internal clock enable */
#define SDHCI_CLOCK_CONTROL_INT_STABLE BIT(1)
#define SDHCI_CLOCK_CONTROL_SD_EN      BIT(2) /* drive the SD clock pin */
/* 10 bit divider: bits 7:0 of it in 15:8, bits 9:8 in 7:6 */
#define SDHCI_CLOCK_CONTROL_DIV(n) \
    ((((uint32_t)(n) & 0xffU) << 8) | ((((uint32_t)(n) >> 8) & 0x3U) << 6))
#define SDHCI_CLOCK_DIV_MAX 1023U

/* Data timeout counter, the longest it goes: TMCLK * 2^27 */
#define SDHCI_TIMEOUT_CONTROL_MAX 0xeU

#define SDHCI_SOFTWARE_RESET_ALL BIT(0)
#define SDHCI_SOFTWARE_RESET_CMD BIT(1)
#define SDHCI_SOFTWARE_RESET_DAT BIT(2)

#define SDHCI_INT_CMD_COMPLETE      BIT(0)
#define SDHCI_INT_TRANSFER_COMPLETE BIT(1)
#define SDHCI_INT_BUFFER_READ_READY BIT(5)
#define SDHCI_INT_ERROR             BIT(15) /* any bit of 31:16 is set */
#define SDHCI_INT_CMD_TIMEOUT       BIT(16)
#define SDHCI_INT_ERROR_MASK        0xffff8000U
#define SDHCI_INT_ALL               0xffffffffU

#define SDHCI_HOST_VERSION_SPEC_MASK 0xffU
#define SDHCI_HOST_VERSION_SPEC_300  2U

#define SDHCI_RESET_TIMEOUT_US        100000
#define SDHCI_CLOCK_STABLE_TIMEOUT_US 150000
#define SDHCI_INHIBIT_TIMEOUT_US      100000
#define SDHCI_CMD_TIMEOUT_US          100000
/* Per block, and for a card to release busy. Cards may take 100ms to read. */
#define SDHCI_DATA_TIMEOUT_US 1000000

static uint8_t sdhci_read8(const struct sdhci *host, unsigned int reg)
{
    return mmio_read8(host->base + reg);
}

static void sdhci_write8(const struct sdhci *host, unsigned int reg, uint8_t val)
{
    mmio_write8(host->base + reg, val);
}

static uint16_t sdhci_read16(const struct sdhci *host, unsigned int reg)
{
    return mmio_read16(host->base + reg);
}

static void sdhci_write16(const struct sdhci *host, unsigned int reg, uint16_t val)
{
    mmio_write16(host->base + reg, val);
}

static uint32_t sdhci_read32(const struct sdhci *host, unsigned int reg)
{
    return mmio_read32(host->base + reg);
}

static void sdhci_write32(const struct sdhci *host, unsigned int reg, uint32_t val)
{
    mmio_write32(host->base + reg, val);
}

/* Start a software reset and wait for the controller to finish it. */
static int sdhci_reset(const struct sdhci *host, uint8_t mask)
{
    uint64_t timeout;

    sdhci_write8(host, SDHCI_SOFTWARE_RESET, mask);

    timeout_start(&timeout, SDHCI_RESET_TIMEOUT_US);
    while (sdhci_read8(host, SDHCI_SOFTWARE_RESET) & mask) {
        if (timeout_expired(&timeout)) {
            return -ETIMEDOUT;
        }
        cpu_relax();
    }
    return 0;
}

static int sdhci_wait_present_state(const struct sdhci *host, uint32_t mask,
                                    uint32_t want)
{
    uint64_t timeout;

    timeout_start(&timeout, SDHCI_INHIBIT_TIMEOUT_US);
    while ((sdhci_read32(host, SDHCI_PRESENT_STATE) & mask) != want) {
        if (timeout_expired(&timeout)) {
            return -ETIMEDOUT;
        }
        cpu_relax();
    }
    return 0;
}

/*
 * Wait for an event in the interrupt status register and clear it. An error
 * from the controller ends the wait: -ETIMEDOUT when the card did not answer
 * the command, -EIO for anything else.
 */
static int sdhci_wait_int(const struct sdhci *host, uint32_t event, uint64_t us)
{
    uint64_t timeout;
    uint32_t status;

    timeout_start(&timeout, us);
    for (;;) {
        status = sdhci_read32(host, SDHCI_INT_STATUS);
        if (status & SDHCI_INT_ERROR_MASK) {
            return (status & SDHCI_INT_CMD_TIMEOUT) ? -ETIMEDOUT : -EIO;
        }
        if (status & event) {
            sdhci_write32(host, SDHCI_INT_STATUS, event);
            return 0;
        }
        if (timeout_expired(&timeout)) {
            return -ETIMEDOUT;
        }
        cpu_relax();
    }
}

/* Read the blocks of a command out of the buffer data port. */
static int sdhci_read_data(const struct sdhci *host, const struct sdhci_cmd *cmd)
{
    uint8_t *buf = cmd->data;
    int rc;

    for (unsigned int b = 0; b < cmd->blocks; b++) {
        rc = sdhci_wait_int(host, SDHCI_INT_BUFFER_READ_READY, SDHCI_DATA_TIMEOUT_US);
        if (rc) {
            return rc;
        }
        for (unsigned int i = 0; i < cmd->block_size; i += 4) {
            uint32_t word = sdhci_read32(host, SDHCI_BUFFER);

            /* The buffer does not have to be word aligned. */
            memcpy(buf, &word, sizeof(word));
            buf += sizeof(word);
        }
    }
    return 0;
}

static void sdhci_read_resp(const struct sdhci *host, struct sdhci_cmd *cmd)
{
    if (cmd->resp_type != SDHCI_RESP_R2) {
        cmd->resp[0] = sdhci_read32(host, SDHCI_RESPONSE);
        return;
    }

    /*
     * The controller drops the CRC, so the registers hold bits 127:8 of the
     * response in bits 119:0. Shift it back up to where the SD specification
     * numbers the fields from.
     */
    for (unsigned int i = 0; i < 4; i++) {
        unsigned int reg = SDHCI_RESPONSE + 4 * (3 - i);

        cmd->resp[i] = sdhci_read32(host, reg) << 8;
        if (i != 3) {
            cmd->resp[i] |= sdhci_read32(host, reg - 4) >> 24;
        }
    }
}

int sdhci_send_cmd(const struct sdhci *host, struct sdhci_cmd *cmd)
{
    bool busy = cmd->resp_type == SDHCI_RESP_R1B;
    bool data = cmd->blocks != 0;
    uint32_t inhibit = SDHCI_PRESENT_STATE_CMD_INHIBIT;
    uint32_t flags;
    uint32_t mode = 0;
    int rc;

    if (data && (!cmd->data || !cmd->block_size || (cmd->block_size & 3))) {
        return -EINVAL;
    }

    switch (cmd->resp_type) {
    case SDHCI_RESP_NONE:
        flags = SDHCI_COMMAND_RESP_NONE;
        break;
    case SDHCI_RESP_R1:
    case SDHCI_RESP_R6:
    case SDHCI_RESP_R7:
        flags =
            SDHCI_COMMAND_RESP_48 | SDHCI_COMMAND_CRC_CHECK | SDHCI_COMMAND_INDEX_CHECK;
        break;
    case SDHCI_RESP_R1B:
        flags = SDHCI_COMMAND_RESP_48_BUSY | SDHCI_COMMAND_CRC_CHECK |
                SDHCI_COMMAND_INDEX_CHECK;
        break;
    case SDHCI_RESP_R2:
        flags = SDHCI_COMMAND_RESP_136 | SDHCI_COMMAND_CRC_CHECK;
        break;
    case SDHCI_RESP_R3:
        flags = SDHCI_COMMAND_RESP_48;
        break;
    default:
        return -EINVAL;
    }

    /* The data lines have to be free for a command that uses them. */
    if (data || busy) {
        inhibit |= SDHCI_PRESENT_STATE_DAT_INHIBIT;
    }
    rc = sdhci_wait_present_state(host, inhibit, 0);
    if (rc) {
        return rc;
    }

    sdhci_write32(host, SDHCI_INT_STATUS, SDHCI_INT_ALL);

    if (data) {
        flags |= SDHCI_COMMAND_DATA;
        mode = SDHCI_TRANSFER_MODE_READ;
        if (cmd->blocks > 1) {
            /* The controller sends the CMD12 that ends a multiple block read. */
            mode |= SDHCI_TRANSFER_MODE_MULTI | SDHCI_TRANSFER_MODE_BLOCK_COUNT |
                    SDHCI_TRANSFER_MODE_AUTO_CMD12;
        }
        sdhci_write16(host, SDHCI_BLOCK_SIZE, cmd->block_size);
        sdhci_write16(host, SDHCI_BLOCK_COUNT, cmd->blocks);
    }
    sdhci_write16(host, SDHCI_TRANSFER_MODE, mode);
    sdhci_write32(host, SDHCI_ARGUMENT, cmd->arg);
    /* Writing the command register sends the command. */
    sdhci_write16(host, SDHCI_COMMAND, SDHCI_COMMAND_INDEX(cmd->index) | flags);

    rc = sdhci_wait_int(host, SDHCI_INT_CMD_COMPLETE, SDHCI_CMD_TIMEOUT_US);
    if (!rc) {
        sdhci_read_resp(host, cmd);
        if (data) {
            rc = sdhci_read_data(host, cmd);
        }
    }
    if (!rc && (data || busy)) {
        rc = sdhci_wait_int(host, SDHCI_INT_TRANSFER_COMPLETE, SDHCI_DATA_TIMEOUT_US);
    }

    if (rc) {
        /* Recover the command and data lines so the next command can be sent. */
        sdhci_reset(host, SDHCI_SOFTWARE_RESET_CMD | SDHCI_SOFTWARE_RESET_DAT);
        sdhci_write32(host, SDHCI_INT_STATUS, SDHCI_INT_ALL);
    }
    return rc;
}

/*
 * Set the PHY up for 3.3V signalling. A software reset of the whole controller
 * puts the PHY back in reset, so this follows every one.
 */
static void sdhci_phy_init(const struct sdhci *host)
{
    uint16_t pad;
    uint8_t delay;

    /* Take the PHY out of reset and set the drive strength of its pads. */
    sdhci_write32(host, SDHCI_PHY_CNFG,
                  SDHCI_PHY_CNFG_RSTN | SDHCI_PHY_CNFG_PAD_SP | SDHCI_PHY_CNFG_PAD_SN);

    /* The clock delay line is stopped while its delay code changes. */
    sdhci_write8(host, SDHCI_PHY_SDCLKDL_CNFG, SDHCI_PHY_SDCLKDL_CNFG_UPDATE);
    sdhci_write8(host, SDHCI_PHY_SDCLKDL_DC, SDHCI_PHY_SDCLKDL_DC_DEFAULT);
    sdhci_write8(host, SDHCI_PHY_DLL_CNFG2, SDHCI_PHY_DLL_CNFG2_JUMPSTEP);
    delay = sdhci_read8(host, SDHCI_PHY_SDCLKDL_CNFG);
    delay &= ~SDHCI_PHY_SDCLKDL_CNFG_UPDATE;
    sdhci_write8(host, SDHCI_PHY_SDCLKDL_CNFG, delay);

    /* Command, data and reset pads: 3.3V receivers, pulled up. */
    pad = SDHCI_PHY_PAD_RXSEL_3V3 | SDHCI_PHY_PAD_WEAKPULL_PULLUP |
          SDHCI_PHY_PAD_TXSLEW_CTRL_P | SDHCI_PHY_PAD_TXSLEW_CTRL_N;
    sdhci_write16(host, SDHCI_PHY_CMDPAD_CNFG, pad);
    sdhci_write16(host, SDHCI_PHY_DATPAD_CNFG, pad);
    sdhci_write16(host, SDHCI_PHY_RSTNPAD_CNFG, pad);

    /* The clock pad only drives. */
    sdhci_write16(host, SDHCI_PHY_CLKPAD_CNFG,
                  SDHCI_PHY_PAD_TXSLEW_CTRL_P | SDHCI_PHY_PAD_TXSLEW_CTRL_N);

    /* Strobe pad: pulled down. */
    pad = SDHCI_PHY_PAD_RXSEL_3V3 | SDHCI_PHY_PAD_WEAKPULL_PULLDOWN |
          SDHCI_PHY_PAD_TXSLEW_CTRL_P | SDHCI_PHY_PAD_TXSLEW_CTRL_N;
    sdhci_write16(host, SDHCI_PHY_STBPAD_CNFG, pad);

    sdhci_write8(host, SDHCI_PHY_DLL_CTRL, SDHCI_PHY_DLL_CTRL_ENABLE);
}

int sdhci_set_clock(struct sdhci *host, uint32_t max_hz)
{
    uint64_t timeout;
    uint32_t div;
    uint16_t clk;

    if (!max_hz) {
        return -EINVAL;
    }

    /* Stop the SD clock before changing the divider. */
    sdhci_write16(host, SDHCI_CLOCK_CONTROL, 0);
    host->clk_hz = 0;

    /* SD clock = base clock / (2 * div), or the base clock when div is 0. */
    if (host->base_clk_hz <= max_hz) {
        div = 0;
    } else {
        div = (host->base_clk_hz + 2 * max_hz - 1) / (2 * max_hz);
        if (div > SDHCI_CLOCK_DIV_MAX) {
            return -EINVAL;
        }
    }

    clk = SDHCI_CLOCK_CONTROL_DIV(div) | SDHCI_CLOCK_CONTROL_INT_EN;
    sdhci_write16(host, SDHCI_CLOCK_CONTROL, clk);

    timeout_start(&timeout, SDHCI_CLOCK_STABLE_TIMEOUT_US);
    while (!(sdhci_read16(host, SDHCI_CLOCK_CONTROL) & SDHCI_CLOCK_CONTROL_INT_STABLE)) {
        if (timeout_expired(&timeout)) {
            return -ETIMEDOUT;
        }
        cpu_relax();
    }

    sdhci_write16(host, SDHCI_CLOCK_CONTROL, clk | SDHCI_CLOCK_CONTROL_SD_EN);
    host->clk_hz = div ? host->base_clk_hz / (2 * div) : host->base_clk_hz;
    return 0;
}

int sdhci_set_bus_width(const struct sdhci *host, unsigned int width)
{
    uint8_t ctrl = sdhci_read8(host, SDHCI_HOST_CONTROL);

    if (width == 4) {
        ctrl |= SDHCI_HOST_CONTROL_4BIT;
    } else if (width == 1) {
        ctrl &= ~SDHCI_HOST_CONTROL_4BIT;
    } else {
        return -EINVAL;
    }
    sdhci_write8(host, SDHCI_HOST_CONTROL, ctrl);
    return 0;
}

int sdhci_init(struct sdhci *host, uintptr_t base, uint32_t base_clk_hz)
{
    uint16_t version;
    int rc;

    if (!base_clk_hz) {
        return -EINVAL;
    }

    host->base = base;
    host->base_clk_hz = base_clk_hz;
    host->clk_hz = 0;

    /* Older controllers divide the clock differently. */
    version = sdhci_read16(host, SDHCI_HOST_VERSION) & SDHCI_HOST_VERSION_SPEC_MASK;
    if (version < SDHCI_HOST_VERSION_SPEC_300) {
        return -ENODEV;
    }

    rc = sdhci_reset(host, SDHCI_SOFTWARE_RESET_ALL);
    if (rc) {
        return rc;
    }

    sdhci_phy_init(host);

    /* Polled only: every event sets its status bit and none interrupts. */
    sdhci_write32(host, SDHCI_INT_ENABLE, SDHCI_INT_ALL);
    sdhci_write32(host, SDHCI_SIGNAL_ENABLE, 0);

    sdhci_write8(host, SDHCI_TIMEOUT_CONTROL, SDHCI_TIMEOUT_CONTROL_MAX);
    sdhci_write8(host, SDHCI_POWER_CONTROL,
                 SDHCI_POWER_CONTROL_3V3 | SDHCI_POWER_CONTROL_ON);
    return 0;
}

int sdhci_shutdown(struct sdhci *host)
{
    sdhci_write16(host, SDHCI_CLOCK_CONTROL, 0);
    host->clk_hz = 0;
    sdhci_write8(host, SDHCI_POWER_CONTROL, 0);

    /* Back to the reset state for the next stage to start from. */
    return sdhci_reset(host, SDHCI_SOFTWARE_RESET_ALL);
}
