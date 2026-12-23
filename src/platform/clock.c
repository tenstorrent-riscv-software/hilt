/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 */

#include <errno.h>
#include <mmio.h>
#include <platform/clock.h>
#include <platform/reset.h>
#include <platform/soc_mmr.h>
#include <stdio.h>
#include <timer.h>
#include <types.h>
#include <util.h>

/* A set bit opens the gate, i.e. the clock runs. */
static void clock_set_cg_enable(uintptr_t addr, uint32_t mask, bool enable)
{
    uint32_t reg = mmio_read32(addr);

    if (enable) {
        reg |= mask;
    } else {
        reg &= ~mask;
    }
    mmio_write32(addr, reg);
    udelay(CLOCK_GATE_DELAY_US);
}

/* Whether every gate in mask is open */
static bool clock_cg_enabled(uintptr_t addr, uint32_t mask)
{
    return (mmio_read32(addr) & mask) == mask;
}

void clock_lsio_set_cg_enable(uint32_t mask, bool enable)
{
    clock_set_cg_enable(SOC_MMR_BASE + MMR_SOC_LSIO_BLK_CG, mask, enable);
}

void clock_bus_set_cg_enable(uint32_t mask, bool enable)
{
    clock_set_cg_enable(SOC_MMR_BASE + MMR_SOC_BUS_CG, mask, enable);
}

void clock_rcpu_set_cg_enable(uint32_t mask, bool enable)
{
    clock_set_cg_enable(SOC_MMR_BASE + MMR_SOC_RCPU_BLK_CG, mask, enable);
}

bool clock_lsio_cg_enabled(uint32_t mask)
{
    return clock_cg_enabled(SOC_MMR_BASE + MMR_SOC_LSIO_BLK_CG, mask);
}

bool clock_rcpu_cg_enabled(uint32_t mask)
{
    return clock_cg_enabled(SOC_MMR_BASE + MMR_SOC_RCPU_BLK_CG, mask);
}

void clock_mm_set_cg_enable(uint32_t mask, bool enable)
{
    clock_set_cg_enable(MM_MMR_BASE + MMR_MM_CLK_GATE_CFG, mask, enable);
}

void clock_hsio_set_cg_enable(uint32_t mask, bool enable)
{
    clock_set_cg_enable(HSIO_MMR_BASE + MMR_HSIO_BLK_CG, mask, enable);
}

void clock_gmac_set_cg_enable(uint32_t mask, bool enable)
{
    clock_set_cg_enable(HSIO_MMR_BASE + MMR_HSIO_GMAC_CRG_CFG, mask, enable);
}

void clock_pcie_set_cg_enable(uint32_t mask, bool enable)
{
    clock_set_cg_enable(PCIE_MMR_BASE + MMR_PCIE_SUBS_CG_CTL, mask, enable);
}

/* All from the 24 MHz oscillator: osc * fb_div / (ref_div * post_div1 * post_div2) */
struct pll_dividers {
    uint8_t ref_div;
    uint8_t post_div1;
    uint8_t post_div2;
    uint16_t fb_div;
};

/* 600 MHz = 24 MHz * 100 / (1 * 4 * 1) */
static const struct pll_dividers rcpu_pll_dividers = {
    .ref_div = 1,
    .post_div1 = 4,
    .post_div2 = 1,
    .fb_div = 100,
};

/* 800 MHz = 24 MHz * 100 / (1 * 3 * 1) */
static const struct pll_dividers nocc_pll_dividers = {
    .ref_div = 1,
    .post_div1 = 3,
    .post_div2 = 1,
    .fb_div = 100,
};

/* 800 MHz = 24 MHz * 100 / (1 * 3 * 1) */
static const struct pll_dividers lpddr_pll_dividers = {
    .ref_div = 1,
    .post_div1 = 3,
    .post_div2 = 1,
    .fb_div = 100,
};

/* 2376 MHz = 24 MHz * 198 / (2 * 1 * 1) */
static const struct pll_dividers mm_pll_dividers = {
    .ref_div = 2,
    .post_div1 = 1,
    .post_div2 = 1,
    .fb_div = 198,
};

/* 800 MHz = 24 MHz * 100 / (1 * 3 * 1) */
static const struct pll_dividers hsio_pll_dividers = {
    .ref_div = 1,
    .post_div1 = 3,
    .post_div2 = 1,
    .fb_div = 100,
};

/* 1500 MHz = 24 MHz * 125 / (2 * 1 * 1) */
static const struct pll_dividers pcie_pll_dividers = {
    .ref_div = 2,
    .post_div1 = 1,
    .post_div2 = 1,
    .fb_div = 125,
};

/* PLL config register */
#define PLL_CFG_BYPASS          BIT(1)
#define PLL_CFG_REF_DIV_SHIFT   2
#define PLL_CFG_REF_DIV_MASK    (0x3fU << PLL_CFG_REF_DIV_SHIFT)
#define PLL_CFG_POST_DIV1_SHIFT 8
#define PLL_CFG_POST_DIV1_MASK  (0x7U << PLL_CFG_POST_DIV1_SHIFT)
#define PLL_CFG_POST_DIV2_SHIFT 11
#define PLL_CFG_POST_DIV2_MASK  (0x7U << PLL_CFG_POST_DIV2_SHIFT)
#define PLL_CFG_FB_DIV_SHIFT    14
#define PLL_CFG_FB_DIV_MASK     (0xfffU << PLL_CFG_FB_DIV_SHIFT)
#define PLL_CFG_LOCK            BIT(31)

/* PLL enable register */
#define PLL_EN_PLL_EN BIT(0) /* 1: PLL is powered on */

#define PLL_LOCK_TIMEOUT_US  100000
#define ASC_RESET_TIMEOUT_US 100000

static uint64_t pll_frequency(uint32_t osc_frequency, const struct pll_dividers *div)
{
    return (uint64_t)osc_frequency * div->fb_div /
           (div->ref_div * div->post_div1 * div->post_div2);
}

static void pll_set_enable(unsigned long en_reg, bool enable)
{
    uint32_t reg = mmio_read32(en_reg);

    if (enable) {
        reg |= PLL_EN_PLL_EN;
    } else {
        reg &= ~PLL_EN_PLL_EN;
    }
    mmio_write32(en_reg, reg);
}

static int pll_init(unsigned long cfg_reg, unsigned long en_reg,
                    const struct pll_dividers *div)
{
    uint64_t timeout;
    uint32_t reg;

    if ((div->ref_div << PLL_CFG_REF_DIV_SHIFT) & ~PLL_CFG_REF_DIV_MASK ||
        (div->post_div1 << PLL_CFG_POST_DIV1_SHIFT) & ~PLL_CFG_POST_DIV1_MASK ||
        (div->post_div2 << PLL_CFG_POST_DIV2_SHIFT) & ~PLL_CFG_POST_DIV2_MASK ||
        (div->fb_div << PLL_CFG_FB_DIV_SHIFT) & ~PLL_CFG_FB_DIV_MASK) {
        return -EINVAL;
    }

    /* The dividers may only change while the PLL is powered down. */
    pll_set_enable(en_reg, false);

    reg = mmio_read32(cfg_reg);
    reg &= ~(PLL_CFG_BYPASS | PLL_CFG_REF_DIV_MASK | PLL_CFG_POST_DIV1_MASK |
             PLL_CFG_POST_DIV2_MASK | PLL_CFG_FB_DIV_MASK);
    reg |= div->ref_div << PLL_CFG_REF_DIV_SHIFT;
    reg |= div->post_div1 << PLL_CFG_POST_DIV1_SHIFT;
    reg |= div->post_div2 << PLL_CFG_POST_DIV2_SHIFT;
    reg |= div->fb_div << PLL_CFG_FB_DIV_SHIFT;
    mmio_write32(cfg_reg, reg);

    pll_set_enable(en_reg, true);

    timeout_start(&timeout, PLL_LOCK_TIMEOUT_US);
    while (!(mmio_read32(cfg_reg) & PLL_CFG_LOCK)) {
        if (timeout_expired(&timeout)) {
            /* Leave a PLL that did not lock powered down. */
            pll_set_enable(en_reg, false);
            return -ETIMEDOUT;
        }
    }

    return 0;
}

/*
 * Put PLLs in bypass to run off the oscillator. This used for subsystem
 * that sit behind the bus and do not have a root clock mux like NOCC and RCPU.
 */
static void pll_bypass_init(unsigned long cfg_reg, unsigned long en_reg)
{
    /* The PLL configuration may only change while the PLL is powered down. */
    pll_set_enable(en_reg, false);
    mmio_write32(cfg_reg, mmio_read32(cfg_reg) | PLL_CFG_BYPASS);
    pll_set_enable(en_reg, true);
}

/*
 * Bring up the PLL of a subsystem that sits behind the bus: release its bus
 * reset, program the PLL with the bus clock gated, and open the gate once the
 * PLL has locked. The gate stays closed if the PLL does not lock.
 */
static int bus_pll_init(uint32_t cfg, uint32_t en, uint32_t bus_rstn, uint32_t bus_cg,
                        const struct pll_dividers *div, bool bypass)
{
    int rc;

    reset_release_bus(bus_rstn);
    clock_bus_set_cg_enable(bus_cg, false);

    if (bypass) {
        pll_bypass_init(SOC_MMR_BASE + cfg, SOC_MMR_BASE + en);
    } else {
        rc = pll_init(SOC_MMR_BASE + cfg, SOC_MMR_BASE + en, div);
        if (rc) {
            return rc;
        }
    }

    clock_bus_set_cg_enable(bus_cg, true);
    return 0;
}

/*
 * There is a PLL for each of the two DDR controllers. Both are brought up,
 * and both bus resets released, even if the first PLL does not lock.
 */
int clock_lpddr_init(bool bypass)
{
    uint32_t reg;
    int rc0, rc1;

    /* Release DDR bus resets prior to writing interleave mode */
    reset_release_bus(SOC_BUS_RSTN_DDRC0_CLK);
    reset_release_bus(SOC_BUS_RSTN_DDRC1_CLK);

    reg = soc_mmr_read(MMR_SOC_MEM_INTLV_MODE);
    reg &= ~SOC_MEM_INTLV_MODE_MASK;
    reg |= SOC_MEM_INTLV_MODE_1GB;
    soc_mmr_write(MMR_SOC_MEM_INTLV_MODE, reg);

    rc0 = bus_pll_init(MMR_SOC_PLL_LPDDR0_CFG, MMR_SOC_PLL_LPDDR0_EN,
                       SOC_BUS_RSTN_DDRC0_CLK, SOC_BUS_CG_DDRC0, &lpddr_pll_dividers,
                       bypass);
    rc1 = bus_pll_init(MMR_SOC_PLL_LPDDR1_CFG, MMR_SOC_PLL_LPDDR1_EN,
                       SOC_BUS_RSTN_DDRC1_CLK, SOC_BUS_CG_DDRC1, &lpddr_pll_dividers,
                       bypass);
    return rc0 ? rc0 : rc1;
}

int clock_mm_init(bool bypass)
{
    return bus_pll_init(MMR_SOC_PLL_MM_CFG, MMR_SOC_PLL_MM_EN, SOC_BUS_RSTN_MM_CLK,
                        SOC_BUS_CG_MM, &mm_pll_dividers, bypass);
}

/* Divider values for the 800 MHz HSIO PLL: each divides by its value plus one */
#define HSIO_DIV2_DVALUE    1 /* 400 MHz */
#define HSIO_DIV4_DVALUE    1
#define HSIO_RTC_DVALUE     23
#define HSIO_CARD_CC_DVALUE 7 /* 100 MHz eMMC and SDIO card clocks */

/*
 * In bypass the card clocks run from the rtc clock, undivided: the oscillator.
 * There is no PLL clock to divide down, so div2 and div4 are left undivided
 * too. The card clock dividers are not used while the rtc clock is selected.
 */
#define HSIO_RTC_BYPASS_DVALUE     0
#define HSIO_DIV2_BYPASS_DVALUE    0
#define HSIO_DIV4_BYPASS_DVALUE    0
#define HSIO_CARD_CC_BYPASS_DVALUE 3

/*
 * Low speed bypass, the default, divides the rtc clock down to 400 kHz, the
 * SD card identification rate, so the card clock never runs faster than that.
 */
#define HSIO_RTC_LOW_SPEED_DVALUE  59
#define HSIO_DIV2_LOW_SPEED_DVALUE 1
#define HSIO_DIV4_LOW_SPEED_DVALUE 1

int clock_hsio_init(bool bypass, bool high_speed)
{
    uint32_t div2 = bypass ? HSIO_DIV2_BYPASS_DVALUE : HSIO_DIV2_DVALUE;
    uint32_t div4 = bypass ? HSIO_DIV4_BYPASS_DVALUE : HSIO_DIV4_DVALUE;
    uint32_t rtc = bypass ? HSIO_RTC_BYPASS_DVALUE : HSIO_RTC_DVALUE;
    uint32_t card_cc = bypass ? HSIO_CARD_CC_BYPASS_DVALUE : HSIO_CARD_CC_DVALUE;
    uint32_t reg;
    int rc;

    if (bypass && !high_speed) {
        div2 = HSIO_DIV2_LOW_SPEED_DVALUE;
        div4 = HSIO_DIV4_LOW_SPEED_DVALUE;
        rtc = HSIO_RTC_LOW_SPEED_DVALUE;
    }

    rc = bus_pll_init(MMR_SOC_PLL_HSIO_CFG, MMR_SOC_PLL_HSIO_EN, SOC_BUS_RSTN_HSIO_CLK,
                      SOC_BUS_CG_HSIO, &hsio_pll_dividers, bypass);
    if (rc) {
        /* The divider registers are behind the HSIO bus, which is not clocked. */
        return rc;
    }

    reg = hsio_mmr_read(MMR_HSIO_CLK_DIV_CFG);
    reg &= ~(HSIO_CLK_DIV_CFG_DIV2_MASK | HSIO_CLK_DIV_CFG_DIV4_MASK |
             HSIO_CLK_DIV_CFG_RTC_MASK | HSIO_CLK_DIV_CFG_EMMC0_CC_MASK |
             HSIO_CLK_DIV_CFG_EMMC1_CC_MASK | HSIO_CLK_DIV_CFG_SDIO0_CC_MASK);
    reg |= div2 << HSIO_CLK_DIV_CFG_DIV2_SHIFT;
    reg |= div4 << HSIO_CLK_DIV_CFG_DIV4_SHIFT;
    reg |= rtc << HSIO_CLK_DIV_CFG_RTC_SHIFT;
    reg |= card_cc << HSIO_CLK_DIV_CFG_EMMC0_CC_SHIFT;
    reg |= card_cc << HSIO_CLK_DIV_CFG_EMMC1_CC_SHIFT;
    reg |= card_cc << HSIO_CLK_DIV_CFG_SDIO0_CC_SHIFT;
    hsio_mmr_write(MMR_HSIO_CLK_DIV_CFG, reg);

    /*
     * Run the eMMC and SDIO card clocks from their dividers off the PLL. The
     * SDIO clock is 400 kHz when the HSIO is in bypass, or 24 MHz in high speed
     * bypass, and 100 MHz when HSIO PLL is enabled.
     */
    reg = hsio_mmr_read(MMR_HSIO_CLK_DIV_CFG1);
    reg &= ~(HSIO_CLK_DIV_CFG1_SDIO1_CC_MASK | HSIO_CLK_DIV_CFG1_EMMC0_CC_CLK_SEL |
             HSIO_CLK_DIV_CFG1_EMMC1_CC_CLK_SEL | HSIO_CLK_DIV_CFG1_SDIO0_CC_CLK_SEL |
             HSIO_CLK_DIV_CFG1_SDIO1_CC_CLK_SEL);
    reg |= card_cc << HSIO_CLK_DIV_CFG1_SDIO1_CC_SHIFT;
    if (!bypass) {
        reg |= HSIO_CLK_DIV_CFG1_EMMC0_CC_CLK_SEL | HSIO_CLK_DIV_CFG1_EMMC1_CC_CLK_SEL |
               HSIO_CLK_DIV_CFG1_SDIO0_CC_CLK_SEL | HSIO_CLK_DIV_CFG1_SDIO1_CC_CLK_SEL;
    }
    hsio_mmr_write(MMR_HSIO_CLK_DIV_CFG1, reg);

    return 0;
}

int clock_pcie_init(bool bypass)
{
    return bus_pll_init(MMR_SOC_PLL_PCIE_CFG, MMR_SOC_PLL_PCIE_EN, SOC_BUS_RSTN_PCIE_CLK,
                        SOC_BUS_CG_PCIE, &pcie_pll_dividers, bypass);
}

/*
 * The RCPU and NOCC have a mux to select PLL or 24MHz oscillator clock. Select
 * the mux for a given config register.
 */
static void select_pll(uint32_t config, bool pll)
{
    uint32_t reg = soc_mmr_read(config);

    if (pll) {
        reg |= SOC_CFG_CLK_SEL;
    } else {
        reg &= ~SOC_CFG_CLK_SEL;
    }
    soc_mmr_write(config, reg);
}

/*
 * Check whether a clock is already running off a locked PLL with the expected dividers.
 * Used to avoid reinitializing PLLs that were setup by the previous stage.
 */
static bool running_on_pll(uint32_t config, uint32_t pll_cfg,
                           const struct pll_dividers *div)
{
    const uint32_t mask = PLL_CFG_LOCK | PLL_CFG_BYPASS | PLL_CFG_REF_DIV_MASK |
                          PLL_CFG_POST_DIV1_MASK | PLL_CFG_POST_DIV2_MASK |
                          PLL_CFG_FB_DIV_MASK;
    const uint32_t want = PLL_CFG_LOCK | div->ref_div << PLL_CFG_REF_DIV_SHIFT |
                          div->post_div1 << PLL_CFG_POST_DIV1_SHIFT |
                          div->post_div2 << PLL_CFG_POST_DIV2_SHIFT |
                          div->fb_div << PLL_CFG_FB_DIV_SHIFT;

    return (soc_mmr_read(config) & SOC_CFG_CLK_SEL) &&
           (soc_mmr_read(pll_cfg) & mask) == want;
}

int clock_rcpu_init(uint32_t osc_frequency, bool haps)
{
    int rc;

    if (running_on_pll(MMR_SOC_RCPU_DIV_CFG, MMR_SOC_PLL_RCPU_CFG, &rcpu_pll_dividers)) {
        time_init(rcpu_clock_frequency(osc_frequency, haps));
        return 0;
    }

    select_pll(MMR_SOC_RCPU_DIV_CFG, false);

    /* The cycle counter that delays and timeouts use follows the RCPU clock. */
    time_init(rcpu_clock_frequency(osc_frequency, haps));

    /* The RCPU has no bus resets to release or clock gating. */
    rc = pll_init(SOC_MMR_BASE + MMR_SOC_PLL_RCPU_CFG, SOC_MMR_BASE + MMR_SOC_PLL_RCPU_EN,
                  &rcpu_pll_dividers);
    if (rc) {
        /* If the PLL failed to lock, keep running in bypass */
        return rc;
    }

    /* If PLL locked, switch the RCPU to run off it. */
    select_pll(MMR_SOC_RCPU_DIV_CFG, true);
    time_init(rcpu_clock_frequency(osc_frequency, haps));
    return rc;
}

int clock_nocc_init(void)
{
    int rc;

    if (running_on_pll(MMR_SOC_NOCC_CLK_CFG, MMR_SOC_PLL_NOCC_CFG, &nocc_pll_dividers)) {
        return 0;
    }

    select_pll(MMR_SOC_NOCC_CLK_CFG, false);

    /*
     * The platform has most likely already released the bus reset for NOCC in
     * order to enable UART prints. Don't rely on this and re-release the reset
     */
    rc = bus_pll_init(MMR_SOC_PLL_NOCC_CFG, MMR_SOC_PLL_NOCC_EN, SOC_BUS_RSTN_NOCC_CLK,
                      SOC_BUS_CG_NOCC, &nocc_pll_dividers, false);
    if (rc) {
        /*
         * If the PLL failed to lock, reenable the clock gate and let the NOCC
         * run in bypass.
         */
        clock_bus_set_cg_enable(SOC_BUS_CG_NOCC, true);
        return rc;
    }

    select_pll(MMR_SOC_NOCC_CLK_CFG, true);
    return 0;
}

/*
 * The Ascalon subsystem has two PLLs. FB clocks the fabric block. SC is the
 * power management clock, for the power and system management components.
 * Both PLLs run from a 100 MHz reference clock, not the oscillator.
 */

/* 800 MHz = 100 MHz * 64 / (2 * 2 * 2) */
static const struct pll_dividers asc_fb_pll_dividers = {
    .ref_div = 2,
    .post_div1 = 2,
    .post_div2 = 2,
    .fb_div = 64,
};

/* 400 MHz = 100 MHz * 64 / (4 * 2 * 2) */
static const struct pll_dividers asc_sc_pll_dividers = {
    .ref_div = 4,
    .post_div1 = 2,
    .post_div2 = 2,
    .fb_div = 64,
};

/* Ascalon PLL config is slightly different from the SoC PLL */
#define ASC_PLL_CFG_PLL_EN BIT(0)
#define ASC_PLL_CFG_DSMEN  BIT(27)
#define ASC_PLL_CFG_INT_EN BIT(30)
#define ASC_PLL_STAT_LOCK  BIT(0)

/* Program an Ascalon PLL, enable it and wait for it to lock. */
static int asc_pll_init(const char *name, uint32_t cfg, uint32_t stat,
                        const struct pll_dividers *div, uint32_t flags)
{
    uint64_t timeout;
    uint32_t reg;

    reg = flags;
    reg |= div->ref_div << PLL_CFG_REF_DIV_SHIFT;
    reg |= div->post_div1 << PLL_CFG_POST_DIV1_SHIFT;
    reg |= div->post_div2 << PLL_CFG_POST_DIV2_SHIFT;
    reg |= div->fb_div << PLL_CFG_FB_DIV_SHIFT;

    /* Write the dividers with the PLL disabled, then enable the PLL. */
    asc_mmr_write(cfg, reg);
    asc_mmr_write(cfg, reg | ASC_PLL_CFG_PLL_EN);

    timeout_start(&timeout, PLL_LOCK_TIMEOUT_US);
    while (!(asc_mmr_read(stat) & ASC_PLL_STAT_LOCK)) {
        if (timeout_expired(&timeout)) {
            printf("clock: Ascalon %s PLL did not lock\n", name);
            return -ETIMEDOUT;
        }
    }
    return 0;
}

static void asc_force_ref_clock(bool force)
{
    /* The bit is active low. */
    if (force) {
        asc_mmr_clear(MMR_ASC_CL_CFG, ASC_CL_CFG_FORCE_SS_TO_REF_CLOCK_N);
    } else {
        asc_mmr_set(MMR_ASC_CL_CFG, ASC_CL_CFG_FORCE_SS_TO_REF_CLOCK_N);
    }
}

int clock_asc_init(void)
{
    uint64_t timeout;
    int fb_rc;
    int sc_rc;

    /* Run all Ascalon clocks from the reference clock while they are set up. */
    asc_force_ref_clock(true);

    /* Run the FB clock from the reference clock while its PLL is set up. */
    asc_mmr_clear(MMR_ASC_SS_FB_CLK_MUX, ASC_SS_FB_CLK_MUX_FB_PLL);

    fb_rc = asc_pll_init("FB", MMR_ASC_FB_PLL_CFG, MMR_ASC_FB_PLL_STAT,
                         &asc_fb_pll_dividers, ASC_PLL_CFG_DSMEN | ASC_PLL_CFG_INT_EN);
    if (!fb_rc) {
        asc_mmr_set(MMR_ASC_SS_FB_CLK_MUX, ASC_SS_FB_CLK_MUX_FB_PLL);
    }

    /* The SC PLL does not depend on the FB one, so it is set up either way. */
    sc_rc = asc_pll_init("SC", MMR_ASC_SC_PLL_CFG, MMR_ASC_SC_PLL_STAT,
                         &asc_sc_pll_dividers, 0);

    asc_mmr_write(MMR_ASC_MMCAB_CFG0, ASC_MMCAB_CFG0_DEFAULT);

    /* Open all Ascalon subsystem clock gates */
    asc_mmr_write(MMR_ASC_SS_CLK_CG, ASC_SS_CLK_CG_ALL);

    /* Wait for the subsystem to come out of its soft reset. */
    timeout_start(&timeout, ASC_RESET_TIMEOUT_US);
    while (!(asc_mmr_read(MMR_ASC_CL_STAT) & ASC_CL_STAT_SFT_RST_DONE)) {
        if (timeout_expired(&timeout)) {
            /* The clocks are left on the reference clock. */
            printf("clock: Ascalon did not come out of soft reset\n");
            return -ETIMEDOUT;
        }
    }

    /*
     * The specification does not say what to do when only one of the PLL is
     * locked. This switches the Ascalon clocks to their own source only if both
     * PLLs are locked.
     */
    if (!fb_rc && !sc_rc) {
        asc_force_ref_clock(false);
        reset_cpl_release(false);
        return 0;
    }

    /* Continue releasing the CPL resets with the cluster in bypass */
    reset_cpl_release(true);
    return fb_rc ? fb_rc : sc_rc;
}

/* Check whether a subsystem bus has been enabled */
static bool bus_enabled(uint32_t bus_rstn, uint32_t bus_cg)
{
    return (soc_mmr_read(MMR_SOC_BUS_RSTN) & bus_rstn) &&
           (soc_mmr_read(MMR_SOC_BUS_CG) & bus_cg);
}

void clock_sd_sys_cfg(unsigned int reg)
{
    uint32_t val = hsio_mmr_read(reg);

    val |= HSIO_SD_SYS_CFG_HOST_REG_VOL_STABLE | HSIO_SD_SYS_CFG_INT_BCLK_STABLE |
           HSIO_SD_SYS_CFG_INT_ACLK_STABLE | HSIO_SD_SYS_CFG_INT_TMCLK_STABLE |
           HSIO_SD_SYS_CFG_CARD_WRITE_PROT_N;
    val &= ~HSIO_SD_SYS_CFG_CARD_DETECT_N;
    hsio_mmr_write(reg, val);
}

#define GMAC_CRG_CFG_ACK_TIMEOUT_US 100

/*
 * The GMAC clock and reset configuration is only taken when DIV_CFG_EN is
 * set: set it, wait for the ack and clear it again.
 */
static int gmac_crg_cfg_apply(void)
{
    uint64_t timeout;

    hsio_mmr_write(MMR_HSIO_GMAC_CRG_CFG,
                   hsio_mmr_read(MMR_HSIO_GMAC_CRG_CFG) | HSIO_GMAC_CRG_CFG_DIV_CFG_EN);

    timeout_start(&timeout, GMAC_CRG_CFG_ACK_TIMEOUT_US);
    while (!(hsio_mmr_read(MMR_HSIO_GMAC_CRG_CFG) & HSIO_GMAC_CRG_CFG_CFG_ACK)) {
        if (timeout_expired(&timeout)) {
            return -ETIMEDOUT;
        }
    }

    hsio_mmr_write(MMR_HSIO_GMAC_CRG_CFG,
                   hsio_mmr_read(MMR_HSIO_GMAC_CRG_CFG) & ~HSIO_GMAC_CRG_CFG_DIV_CFG_EN);
    return 0;
}

int clock_device_init(void)
{
    /*
     * The RCPU and LSIO blocks are not behind a bus gate: they also work with
     * the RCPU and NOCC left running in bypass.
     */
    clock_rcpu_set_cg_enable(SOC_RCPU_BLK_CG_ALL, true);
    clock_lsio_set_cg_enable(SOC_LSIO_BLK_CG_ALL, true);

    /*
     * Reset every block and release it again, so one that an earlier stage
     * used does not keep its state. UART0 is left alone: it is the console. OTP is also
     * left alone since it will reenable auto-refresh with timing defaulting to 24 MHz.
     */
    reset_hold_lsio(SOC_LSIO_BLK_RST_ALL & ~SOC_LSIO_BLK_RST_UART0);
    reset_hold_rcpu(SOC_RCPU_BLK_RST_ALL & ~SOC_RCPU_BLK_RST_OTP);
    reset_hold_aplic();

    reset_release_rcpu(SOC_RCPU_BLK_RST_ALL);
    reset_release_lsio(SOC_LSIO_BLK_RST_ALL);
    reset_release_aplic();

    /*
     * For subsystems that sit on buses that need to be enabled, check they are
     * enabled before trying to access the registers in the subsystem. Accessing
     * them otherwise hangs the bus.
     */
    if (bus_enabled(SOC_BUS_RSTN_MM_CLK, SOC_BUS_CG_MM)) {
        clock_mm_set_cg_enable(MM_CLK_GATE_CFG_ALL, true);
        reset_hold_mm(MM_RSTN_ALL);
        reset_release_mm(MM_RSTN_ALL);
    } else {
        printf("clock: MM bus is not enabled, skipping its devices\n");
    }

    if (bus_enabled(SOC_BUS_RSTN_HSIO_CLK, SOC_BUS_CG_HSIO)) {
        clock_hsio_set_cg_enable(HSIO_BLK_CG_ALL, true);
        reset_hold_hsio(HSIO_BLK_RST_ALL);
        reset_release_hsio(HSIO_BLK_RST_ALL);

        clock_sd_sys_cfg(MMR_HSIO_EMMC0_SYS_CFG);
        clock_sd_sys_cfg(MMR_HSIO_EMMC1_SYS_CFG);
        clock_sd_sys_cfg(MMR_HSIO_SDIO0_SYS_CFG);
        clock_sd_sys_cfg(MMR_HSIO_SDIO1_SYS_CFG);

        /* The GMACs have their clock gates and resets in a register of their own */
        clock_gmac_set_cg_enable(HSIO_GMAC_CRG_CFG_XCLK_ALL, true);
        reset_release_gmac(HSIO_GMAC_CRG_CFG_XRSTN_ALL);
        if (gmac_crg_cfg_apply()) {
            printf("clock: GMAC clock and reset configuration was not acked\n");
        }
    } else {
        printf("clock: HSIO bus is not enabled, skipping its devices\n");
    }

    if (bus_enabled(SOC_BUS_RSTN_PCIE_CLK, SOC_BUS_CG_PCIE)) {
        clock_pcie_set_cg_enable(PCIE_SUBS_CG_CTL_ALL, true);
        reset_hold_pcie(PCIE_SUBS_RST_CTL_ALL);
        reset_release_pcie(PCIE_SUBS_RST_CTL_ALL);
    } else {
        printf("clock: PCIe bus is not enabled, skipping its devices\n");
    }

    return 0;
}

static bool nocc_on_pll(void)
{
    return soc_mmr_read(MMR_SOC_NOCC_CLK_CFG) & SOC_CFG_CLK_SEL;
}

static uint64_t nocc_clock_frequency(uint32_t osc_frequency, bool haps)
{
    /*
     * The HAPS models have no PLL: the NOCC clock stays at the oscillator rate
     * whichever source is selected.
     */
    if (haps || !nocc_on_pll()) {
        return osc_frequency;
    }
    return pll_frequency(osc_frequency, &nocc_pll_dividers);
}

uint64_t uart_clock_frequency(uint32_t osc_frequency, bool haps)
{
    uint32_t div4;

    /* The HAPS models clock the UARTs at the oscillator rate. */
    if (haps) {
        return osc_frequency;
    }

    /* The UARTs run from the NOCC clock through the div4 divisor */
    div4 = (soc_mmr_read(MMR_SOC_NOCC_CLK_CFG) & SOC_NOCC_CLK_CFG_DIV4_MASK) >>
           SOC_NOCC_CLK_CFG_DIV4_SHIFT;
    return nocc_clock_frequency(osc_frequency, haps) / (div4 + 1);
}

uint64_t qspi_clock_frequency(uint32_t osc_frequency, bool haps)
{
    return nocc_clock_frequency(osc_frequency, haps);
}

/* The HSIO PLL output is the oscillator while the PLL is off or bypassed. */
static uint64_t hsio_clock_frequency(uint32_t osc_frequency)
{
    if (!(soc_mmr_read(MMR_SOC_PLL_HSIO_EN) & PLL_EN_PLL_EN) ||
        (soc_mmr_read(MMR_SOC_PLL_HSIO_CFG) & PLL_CFG_BYPASS)) {
        return osc_frequency;
    }
    return pll_frequency(osc_frequency, &hsio_pll_dividers);
}

uint64_t sdio_clock_frequency(uint32_t osc_frequency, bool haps, unsigned int dev)
{
    uint32_t cfg, cfg1, div;

    /* The HAPS models clock the SD controller at the oscillator rate. */
    if (haps) {
        return osc_frequency;
    }

    /*
     * The dividers are behind the HSIO bus. If the bus is not out of reset
     * assume still in bypass.
     */
    if (!bus_enabled(SOC_BUS_RSTN_HSIO_CLK, SOC_BUS_CG_HSIO)) {
        return osc_frequency;
    }

    cfg = hsio_mmr_read(MMR_HSIO_CLK_DIV_CFG);
    cfg1 = hsio_mmr_read(MMR_HSIO_CLK_DIV_CFG1);

    /*
     * The card clock is either the HSIO rtc clock, divided from the
     * oscillator, or the HSIO PLL clock through the controller's card clock
     * divider.
     */
    if (!(cfg1 & (dev ? HSIO_CLK_DIV_CFG1_SDIO1_CC_CLK_SEL
                      : HSIO_CLK_DIV_CFG1_SDIO0_CC_CLK_SEL))) {
        div = (cfg & HSIO_CLK_DIV_CFG_RTC_MASK) >> HSIO_CLK_DIV_CFG_RTC_SHIFT;
        return osc_frequency / (div + 1);
    }

    if (dev) {
        div =
            (cfg1 & HSIO_CLK_DIV_CFG1_SDIO1_CC_MASK) >> HSIO_CLK_DIV_CFG1_SDIO1_CC_SHIFT;
    } else {
        div = (cfg & HSIO_CLK_DIV_CFG_SDIO0_CC_MASK) >> HSIO_CLK_DIV_CFG_SDIO0_CC_SHIFT;
    }
    return hsio_clock_frequency(osc_frequency) / (div + 1);
}

static bool rcpu_on_pll(void)
{
    return soc_mmr_read(MMR_SOC_RCPU_DIV_CFG) & SOC_CFG_CLK_SEL;
}

uint64_t rcpu_clock_frequency(uint32_t osc_frequency, bool haps)
{
    /*
     * HAPs models have no PLLs. The clock source remains osc_frequency even
     * when PLL is selected.
     */
    if (haps || !rcpu_on_pll()) {
        return osc_frequency;
    }
    return pll_frequency(osc_frequency, &rcpu_pll_dividers);
}

uint64_t mtimer_clock_frequency(uint32_t osc_frequency, bool haps)
{
    uint32_t cfg, div4, rtc;

    /* A HAPS model has no PLL and divides its oscillator by 24. */
    if (haps) {
        return osc_frequency / 24;
    }

    /*
     * The machine timer counts rcpu_rtc_clk: the RCPU clock through its div4
     * and rtc dividers. The default values are  4 and by 24, which is
     * 6.25 MHz with the RCPU on its 600 MHz PLL.
     */
    cfg = soc_mmr_read(MMR_SOC_RCPU_DIV_CFG);
    div4 = (cfg & SOC_RCPU_DIV_CFG_DIV4_MASK) >> SOC_RCPU_DIV_CFG_DIV4_SHIFT;
    rtc = (cfg & SOC_RCPU_DIV_CFG_RTC_MASK) >> SOC_RCPU_DIV_CFG_RTC_SHIFT;
    return rcpu_clock_frequency(osc_frequency, haps) / (div4 + 1) / (rtc + 1);
}

uint64_t otp_clock_frequency(uint32_t osc_frequency, bool haps)
{
    uint32_t div2;

    /* The HAPS models clock the OTP controller at the oscillator rate. */
    if (haps) {
        return osc_frequency;
    }

    div2 = (soc_mmr_read(MMR_SOC_RCPU_DIV_CFG) & SOC_RCPU_DIV_CFG_DIV2_MASK) >>
           SOC_RCPU_DIV_CFG_DIV2_SHIFT;
    return rcpu_clock_frequency(osc_frequency, haps) / (div2 + 1);
}
