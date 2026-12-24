/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 */

#include <platform/reset.h>
#include <platform/soc_mmr.h>
#include <timer.h>
#include <types.h>

/*
 * A cleared bit holds the block in reset and a set bit takes it out of reset,
 * so the bits are cleared to assert the reset.
 */
static void reset_set_bits(unsigned int reg, uint32_t mask)
{
    soc_mmr_write(reg, soc_mmr_read(reg) | mask);
}

static void reset_clear_bits(unsigned int reg, uint32_t mask)
{
    soc_mmr_write(reg, soc_mmr_read(reg) & ~mask);
}

/* Whether every block in mask is out of reset */
static bool reset_bits_released(unsigned int reg, uint32_t mask)
{
    return (soc_mmr_read(reg) & mask) == mask;
}

void reset_hold_bus(uint32_t mask)
{
    reset_clear_bits(MMR_SOC_BUS_RSTN, mask);
}

void reset_release_bus(uint32_t mask)
{
    reset_set_bits(MMR_SOC_BUS_RSTN, mask);
}

void reset_hold_lsio(uint32_t mask)
{
    reset_clear_bits(MMR_SOC_LSIO_BLK_RST, mask);
}

void reset_release_lsio(uint32_t mask)
{
    reset_set_bits(MMR_SOC_LSIO_BLK_RST, mask);
}

void reset_hold_rcpu(uint32_t mask)
{
    reset_clear_bits(MMR_SOC_RCPU_BLK_RST, mask);
}

void reset_release_rcpu(uint32_t mask)
{
    reset_set_bits(MMR_SOC_RCPU_BLK_RST, mask);
}

bool reset_lsio_released(uint32_t mask)
{
    return reset_bits_released(MMR_SOC_LSIO_BLK_RST, mask);
}

bool reset_rcpu_released(uint32_t mask)
{
    return reset_bits_released(MMR_SOC_RCPU_BLK_RST, mask);
}

void reset_hold_aplic(void)
{
    reset_clear_bits(MMR_SOC_APLIC_BLK_RST, SOC_APLIC_BLK_RST_APLIC);
}

void reset_release_aplic(void)
{
    reset_set_bits(MMR_SOC_APLIC_BLK_RST, SOC_APLIC_BLK_RST_APLIC);
}

void reset_hold_mm(uint32_t mask)
{
    mm_mmr_write(MMR_MM_RSTN, mm_mmr_read(MMR_MM_RSTN) & ~mask);
}

void reset_release_mm(uint32_t mask)
{
    mm_mmr_write(MMR_MM_RSTN, mm_mmr_read(MMR_MM_RSTN) | mask);
}

void reset_hold_hsio(uint32_t mask)
{
    hsio_mmr_write(MMR_HSIO_BLK_RST, hsio_mmr_read(MMR_HSIO_BLK_RST) & ~mask);
}

void reset_release_hsio(uint32_t mask)
{
    hsio_mmr_write(MMR_HSIO_BLK_RST, hsio_mmr_read(MMR_HSIO_BLK_RST) | mask);
}

void reset_hold_gmac(uint32_t mask)
{
    hsio_mmr_write(MMR_HSIO_GMAC_CRG_CFG, hsio_mmr_read(MMR_HSIO_GMAC_CRG_CFG) & ~mask);
}

void reset_release_gmac(uint32_t mask)
{
    hsio_mmr_write(MMR_HSIO_GMAC_CRG_CFG, hsio_mmr_read(MMR_HSIO_GMAC_CRG_CFG) | mask);
}

void reset_hold_pcie(uint32_t mask)
{
    pcie_mmr_write(MMR_PCIE_SUBS_RST_CTL, pcie_mmr_read(MMR_PCIE_SUBS_RST_CTL) & ~mask);
}

void reset_release_pcie(uint32_t mask)
{
    pcie_mmr_write(MMR_PCIE_SUBS_RST_CTL, pcie_mmr_read(MMR_PCIE_SUBS_RST_CTL) | mask);
}

static void cpl_rstctrl_set(unsigned int reg, uint32_t mask, bool set)
{
    uint32_t val = cpl_rstctrl_mmr_read(reg);

    if (set) {
        val |= mask;
    } else {
        val &= ~mask;
    }
    cpl_rstctrl_mmr_write(reg, val);
}

/*
 * The reference clock may only be forced 16 clock cycles after the subsystem
 * has come out of reset, in clock_asc_init(). The Ascalon clocks are no slower
 * than the 100 MHz reference clock, so 16 cycles is at most 160 ns.
 *
 * udelay() is timed from the RCPU clock, so the delay does not change with the
 * rate of the Ascalon clocks. 1 ms is far longer than needed: it covers 16
 * cycles of a clock as slow as 16 kHz.
 */
#define CPL_RESET_DELAY_US 1000

void reset_cpl_release(bool keep_ref_clock)
{
    udelay(CPL_RESET_DELAY_US);

    /* Run all CPL clocks from the reference clock while the resets change. */
    cpl_rstctrl_set(MMR_CPL_RSTCTRL_WARM_RESET,
                    CPL_RSTCTRL_WARM_RESET_FORCE_SS_TO_REF_CLOCK_N, false);

    /* Assert the warm reset, then the cold reset. */
    cpl_rstctrl_set(MMR_CPL_RSTCTRL_WARM_RESET, CPL_RSTCTRL_WARM_RESET_CLUSTER_N, false);
    cpl_rstctrl_set(MMR_CPL_RSTCTRL_COLD_RESET, CPL_RSTCTRL_COLD_RESET_CLUSTER_N, false);

    /* Release them in the opposite order. */
    cpl_rstctrl_set(MMR_CPL_RSTCTRL_COLD_RESET, CPL_RSTCTRL_COLD_RESET_CLUSTER_N, true);
    cpl_rstctrl_set(MMR_CPL_RSTCTRL_WARM_RESET, CPL_RSTCTRL_WARM_RESET_CLUSTER_N, true);

    if (keep_ref_clock) {
        return;
    }

    /* Switch the CPL clocks back to their own source. */
    cpl_rstctrl_set(MMR_CPL_RSTCTRL_WARM_RESET,
                    CPL_RSTCTRL_WARM_RESET_FORCE_SS_TO_REF_CLOCK_N, true);
}
