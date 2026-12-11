/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 */

#ifndef __PLATFORM_ATLANTIS_H__
#define __PLATFORM_ATLANTIS_H__

#include <types.h>

struct boot_image;

int platform_atlantis_init(void);

/* True when running from the mask ROM as the bootrom, false when loaded into SRAM */
bool platform_atlantis_is_bootrom(void);

/* The firmware pieces this stage boots, in load order. */
const struct boot_image *platform_atlantis_boot_images(size_t *count);

int platform_atlantis_load_boot_image(const struct boot_image *image, uint32_t *entry);

/* The boot medium the RCPU was told to boot from, SOC_RCPU_BOOT_MODE_SEL_* */
uint32_t get_boot_mode(void);

const char *platform_atlantis_boot_mode_name(void);
const char *platform_atlantis_boot_cause_name(void);

/*
 * Address of the struct boot_settings to hand to the next stage in a1,
 * 0 when this stage does not provide one.
 */
uintptr_t platform_atlantis_boot_settings(void);

const char *platform_atlantis_platform_name(void);

/*
 * What the platform in the boot settings is and which subsystems it has. Each
 * HAPS model leaves some of them out.
 */
bool is_haps(void);
bool has_pcie(void);
bool has_hsio(void);
bool has_mm(void);

#endif /* __PLATFORM_ATLANTIS_H__ */
