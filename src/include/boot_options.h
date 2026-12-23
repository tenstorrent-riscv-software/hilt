/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Boot options are the bits of the options member of the boot settings and
 * of the boot info. The platform types both of them hold are here as well.
 */

#pragma once

#include <util.h>

#define BOOT_OPTIONS_SRAM_BOOT       BIT(0) /* Ascalon boots from SRAM, not DDR */
#define BOOT_OPTIONS_NO_DDR_TRAINING BIT(1) /* DDR training is not run */
#define BOOT_OPTIONS_NO_WATCHDOG     BIT(2) /* the watchdogs are not started */
#define BOOT_OPTIONS_RCPU_BYPASS     BIT(3) /* Leave the RCPU and NOCC PLLs in bypass */
#define BOOT_OPTIONS_HSIO_BYPASS     BIT(4) /* Leave the HSIO PLL in bypass */
/* When the HSIO is in bypass, run at 24MHz instead of 400Khz default */
#define BOOT_OPTIONS_SD_HIGH_SPEED BIT(5)
/* Read the SD card with multiple block reads, not one block per command */
#define BOOT_OPTIONS_SD_MULTIBLOCK BIT(6)
/* Leave the Ascalon cores at the boot pstate, 800MHz, instead of raising it */
#define BOOT_OPTIONS_ASC_BOOT_PSTATE BIT(7)
/*
 * Do not load the images from the boot medium: they are already in memory,
 * for example put there over JTAG, so jump to them where they are.
 */
#define BOOT_OPTIONS_BYPASS_LOAD_IMAGES BIT(8)

/* The platform member of the boot settings and of the boot info */
#define PLATFORM_UNKNOWN   0u
#define PLATFORM_EVB       1u /* EVB, and QEMU */
#define PLATFORM_SLT       2u
#define PLATFORM_HAPS_BOOT 3u /* HAPS boot model */
#define PLATFORM_HAPS_PCIE 4u /* HAPS PCIe model */
