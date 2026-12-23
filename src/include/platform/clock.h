/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Clock rates on the Atlantis SoC, in Hz, given the frequency of the
 * oscillator it runs from.
 */

#pragma once

#include <types.h>

/* Release clock gating for different subsystems */
void clock_lsio_set_cg_enable(uint32_t mask, bool enable);

void clock_bus_set_cg_enable(uint32_t mask, bool enable);

void clock_rcpu_set_cg_enable(uint32_t mask, bool enable);

void clock_mm_set_cg_enable(uint32_t mask, bool enable);

void clock_hsio_set_cg_enable(uint32_t mask, bool enable);

void clock_gmac_set_cg_enable(uint32_t mask, bool enable);

void clock_pcie_set_cg_enable(uint32_t mask, bool enable);

/* Whether all the clock gate of a given mask is open. */
bool clock_lsio_cg_enabled(uint32_t mask);
bool clock_rcpu_cg_enabled(uint32_t mask);

/*
 * DDR, MM, HSIO, and PCIe all sit behind bus. They have an option for running
 * the PLL in bypass to run off the external oscillator. Set bypass to true to
 * initialize these subsystems with the PLL in bypass.
 *
 * RCPU and NOCC have a root clock mux which is used to run in bypass instead of
 * the PLL bypass.
 */
int clock_lpddr_init(bool bypass);

int clock_mm_init(bool bypass);

/*
 * high_speed only applies in bypass: it runs the eMMC and SDIO card clocks at
 * the oscillator rate instead of 400 kHz.
 */
int clock_hsio_init(bool bypass, bool high_speed);

int clock_pcie_init(bool bypass);

/* Enable the RCPU PLL and run the RCPU off it, unless it already runs off it */
int clock_rcpu_init(uint32_t osc_frequency, bool haps);

/* Enable the NOCC PLL and run the NOCC off it, unless it already runs off it */
int clock_nocc_init(void);

/* Enable the PLLs of the Ascalon subsystem. */
int clock_asc_init(void);

/* Bring up all devices. This should be done after the PLLs are enabled. */
int clock_device_init(void);

/*
 * HAPs models have no PLL. Even if the PLL is enabled and selected they will
 * run off the osc_frequency.
 */

/* Reference clock of the UARTs: the NOCC clock through its div4 divider */
uint64_t uart_clock_frequency(uint32_t osc_frequency, bool haps);

/* Reference clock of the QSPI controller: the NOCC clock */
uint64_t qspi_clock_frequency(uint32_t osc_frequency, bool haps);

/*
 * Reference clock for SDIO controller dev (0 or 1); dervived from the HSIO
 * clock.
 */
uint64_t sdio_clock_frequency(uint32_t osc_frequency, bool haps, unsigned int dev);

/* The RCPU can run in bypass off the oscillator or off the PLL at 600MHz */
uint64_t rcpu_clock_frequency(uint32_t osc_frequency, bool haps);

/* Rate of the RCPU machine timer, which counts rcpu_rtc_clk */
uint64_t mtimer_clock_frequency(uint32_t osc_frequency, bool haps);

/* Clock of the OTP controller: the RCPU clock through its div2 divider */
uint64_t otp_clock_frequency(uint32_t osc_frequency, bool haps);

/*
 * Set the HSIO_SYS_CFG register for a eMMC or SDIO device. This tells the SD
 * host controller that the supply and clocks are stable.
 */
void clock_sd_sys_cfg(unsigned int reg);
