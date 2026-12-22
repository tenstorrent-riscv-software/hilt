/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Helper functions for accessing reset control on Atlantis. The bus reset is
 * the top level reset and must be released before trying to access some
 * subsystems; MM, HSIO, GMAC. The RCPU and LSIO are not held in reset on boot
 * and do not need to be released from the bus reset.
 */

#pragma once

#include <types.h>

/*
 * reset_hold_<block>() puts the blocks in the mask in reset and
 * reset_release_<block>() releases them from reset.
 */

/* Bus resets, SOC_BUS_RSTN_* */
void reset_hold_bus(uint32_t mask);
void reset_release_bus(uint32_t mask);

/* LSIO peripheral resets, SOC_LSIO_BLK_RST_* */
void reset_hold_lsio(uint32_t mask);
void reset_release_lsio(uint32_t mask);

/* RCPU peripheral resets, SOC_RCPU_BLK_RST_* */
void reset_hold_rcpu(uint32_t mask);
void reset_release_rcpu(uint32_t mask);

/* Whether the blocks in mask are all out of reset. */
bool reset_lsio_released(uint32_t mask);
bool reset_rcpu_released(uint32_t mask);

/* The APLIC reset */
void reset_hold_aplic(void);
void reset_release_aplic(void);

/*
 * The MM, HSIO and GMAC registers are behind the MM and HSIO buses. The bus
 * reset and clocking must be started before accessing these register spaces.
 */

/* MM block resets, MM_RSTN_* */
void reset_hold_mm(uint32_t mask);
void reset_release_mm(uint32_t mask);

/* HSIO block resets, HSIO_BLK_RST_* */
void reset_hold_hsio(uint32_t mask);
void reset_release_hsio(uint32_t mask);

/* GMAC resets, HSIO_GMAC_CRG_CFG_GMAC*_XRSTN */
void reset_hold_gmac(uint32_t mask);
void reset_release_gmac(uint32_t mask);

/* PCIe subsystem resets, PCIE_SUBS_RST_CTL_* */
void reset_hold_pcie(uint32_t mask);
void reset_release_pcie(uint32_t mask);

/*
 * Put the CPL through a cold and warm reset. This must be run after the Ascalon
 * PLLs are up.
 *
 * @param keep_ref_clock true if the CPL should continue running off bypass.
 * Only used for failure cases when Ascalon PLL's failed to lock..
 */
void reset_cpl_release(bool keep_ref_clock);
