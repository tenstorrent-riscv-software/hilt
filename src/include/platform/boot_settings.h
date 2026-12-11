/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 *
 * Boot settings is a struct defining the settings HILT starts with. boot
 * settings sits at a fixed offset so they can be read and changed without
 * rebuilding HILT.
 */

#pragma once

#include <boot_options.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <util.h>

#define BOOT_SETTINGS_MAGIC   0x54455342u /* "BSET" */
#define BOOT_SETTINGS_VERSION 1u          /* minor version */

/* Bytes reserved for the boot settings in the image */
#define BOOT_SETTINGS_RESERVED_SIZE 0x100u

#define BOOT_SETTINGS_FLAGS_OVERRIDE_PLATFORM         BIT(0)
#define BOOT_SETTINGS_FLAGS_OVERRIDE_BAUD             BIT(1)
#define BOOT_SETTINGS_FLAGS_OVERRIDE_FREQUENCY        BIT(2)
#define BOOT_SETTINGS_FLAGS_OVERRIDE_CPL_CLUSTER_FUSE BIT(3)
#define BOOT_SETTINGS_FLAGS_OVERRIDE_CPL_RESET_VECTOR BIT(4)

struct boot_settings {
    uint32_t magic;            /* 0x00: BOOT_SETTINGS_MAGIC */
    uint16_t size;             /* 0x04: size of this struct in bytes */
    uint16_t version;          /* 0x06: BOOT_SETTINGS_VERSION */
    uint32_t flags;            /* 0x08: BOOT_SETTINGS_FLAGS_OVERRIDE_* */
    uint8_t platform;          /* 0x0c: PLATFORM_*, see boot_options.h */
    uint8_t reserved;          /* 0x0d: zero */
    uint16_t options;          /* 0x0e: BOOT_OPTIONS_*, see boot_options.h */
    uint32_t baud;             /* 0x10: console baud rate */
    uint32_t frequency;        /* 0x14: External ref clock in Hz, 0: platform's default */
    uint64_t cpl_cluster_fuse; /* 0x18: the CPL's cluster fuse word */
    uint64_t cpl_reset_vector; /* 0x20: where the Ascalon cores start */
};

_Static_assert(offsetof(struct boot_settings, flags) == 0x08, "boot_settings layout");
_Static_assert(offsetof(struct boot_settings, platform) == 0x0c, "boot_settings layout");
_Static_assert(offsetof(struct boot_settings, options) == 0x0e, "boot_settings layout");
_Static_assert(offsetof(struct boot_settings, baud) == 0x10, "boot_settings layout");
_Static_assert(offsetof(struct boot_settings, frequency) == 0x14, "boot_settings layout");
_Static_assert(offsetof(struct boot_settings, cpl_cluster_fuse) == 0x18,
               "boot_settings layout");
_Static_assert(offsetof(struct boot_settings, cpl_reset_vector) == 0x20,
               "boot_settings layout");
_Static_assert(sizeof(struct boot_settings) == 0x28, "boot_settings layout");
_Static_assert(sizeof(struct boot_settings) <= BOOT_SETTINGS_RESERVED_SIZE,
               "boot_settings has outgrown its reservation");

/* Platform type */
uint8_t boot_settings_platform(void);

/* Check the header information of the boot settings */
bool boot_settings_valid(void);

/* Whether a BOOT_SETTINGS_FLAGS_OVERRIDE_* flag is set: the user set that member */
bool boot_settings_get_flag(uint32_t flag);

/* Whether a BOOT_OPTIONS_* option is set */
bool boot_settings_get_option(uint16_t option);

/* All of the BOOT_OPTIONS_* that are set */
uint16_t boot_settings_options(void);

/* External reference clock frequency in Hz */
uint32_t boot_settings_frequency(void);

/* Console baud rate */
uint32_t boot_settings_baud(void);

/*
 * The CPL's cluster fuse word and where the Ascalon cores start. Each holds a
 * value only when its BOOT_SETTINGS_FLAGS_OVERRIDE_* flag is set.
 */
uint64_t boot_settings_cpl_cluster_fuse(void);
uint64_t boot_settings_cpl_reset_vector(void);

/*
 * What the platform in the boot settings is and which subsystems it has. Each
 * HAPS model leaves some of them out.
 */
bool is_haps(void);
bool has_pcie(void);
bool has_hsio(void);
bool has_mm(void);
bool has_otp(void);
