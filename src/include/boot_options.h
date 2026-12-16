/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Boot options are the bits of the options member of the boot settings and
 * of the boot info.
 */

#pragma once

#define BOOT_OPTIONS_SRAM_BOOT       BIT(0) /* Ascalon boots from SRAM, not DDR */
#define BOOT_OPTIONS_NO_DDR_TRAINING BIT(1) /* DDR training is not run */
#define BOOT_OPTIONS_NO_WATCHDOG     BIT(2) /* the watchdogs are not started */
#define BOOT_OPTIONS_RCPU_BYPASS     BIT(3) /* Leave the RCPU and NOCC PLLs in bypass */
#define BOOT_OPTIONS_HSIO_BYPASS     BIT(4) /* Leave the HSIO PLL in bypass */
/* When the HSIO is in bypass, run at 24MHz instead of 400Khz default */
#define BOOT_OPTIONS_SD_HIGH_SPEED BIT(5)
