/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Boot options are the bits of the options member of the boot settings and
 * of the boot info.
 */

#pragma once

#define BOOT_OPTIONS_SRAM_BOOT       (1u << 0) /* Ascalon boots from SRAM, not DDR */
#define BOOT_OPTIONS_NO_DDR_TRAINING (1u << 1) /* DDR training is not run */
#define BOOT_OPTIONS_NO_WATCHDOG     (1u << 2) /* the watchdogs are not started */
