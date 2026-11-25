/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 */

#include <platform/reset.h>
#include <platform/soc_mmr.h>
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
