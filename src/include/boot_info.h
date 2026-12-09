/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Boot info is a table populated by HILT which is passed to the next stage. It
 * contains information about how the system was booted.
 *
 * A definition of this table is copied to the runtime firmware.
 */
#pragma once

#include <boot_options.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BOOT_INFO_MAGIC   0x464E4942u /* "BINF" */
#define BOOT_INFO_VERSION 1u          /* minor version */

#define BOOT_INFO_FLAGS_CPL_CLUSTER_FUSE (1u << 0)
#define BOOT_INFO_FLAGS_CPL_RESET_VECTOR (1u << 1)

/*
 * Little-endian, naturally aligned, no implicit padding. A member never moves
 * or changes meaning: a new one is added at the end, an optional one with
 * the next free flag, and size tells the reader whether it is there.
 */
struct boot_info {
    uint32_t magic;            /* 0x00: BOOT_INFO_MAGIC */
    uint16_t size;             /* 0x04: bytes of this struct that are filled in */
    uint16_t version;          /* 0x06: BOOT_INFO_VERSION */
    uint16_t options;          /* 0x08: BOOT_OPTIONS_*, see boot_options.h */
    uint8_t reserved;          /* 0x0a: zero */
    uint8_t platform;          /* 0x0b: PLATFORM_*, see boot_options.h */
    uint32_t flags;            /* 0x0c: BOOT_INFO_FLAGS_* */
    uint32_t mtimer_frequency; /* 0x10: rate of the RCPU machine timer in Hz */
    uint32_t uart_frequency;   /* 0x14: rate of the LSIO peripheral clock in Hz */
    uint64_t cpl_cluster_fuse; /* 0x18: optional, the CPL's cluster fuse word */
    uint64_t cpl_reset_vector; /* 0x20: optional, where the Ascalon cores start */
};

_Static_assert(offsetof(struct boot_info, options) == 0x08, "boot_info layout");
_Static_assert(offsetof(struct boot_info, platform) == 0x0b, "boot_info layout");
_Static_assert(offsetof(struct boot_info, flags) == 0x0c, "boot_info layout");
_Static_assert(offsetof(struct boot_info, mtimer_frequency) == 0x10, "boot_info layout");
_Static_assert(offsetof(struct boot_info, uart_frequency) == 0x14, "boot_info layout");
_Static_assert(offsetof(struct boot_info, cpl_cluster_fuse) == 0x18, "boot_info layout");
_Static_assert(offsetof(struct boot_info, cpl_reset_vector) == 0x20, "boot_info layout");
_Static_assert(sizeof(struct boot_info) == 0x28, "boot_info layout");

/* Whether every BOOT_INFO_FLAGS_* bit in flags is set in the boot info */
static inline bool boot_info_flag_set(const struct boot_info *info, uint32_t flags)
{
    return (info->flags & flags) == flags;
}

/* Whether every BOOT_OPTIONS_* bit in options is set in the boot info */
static inline bool boot_info_option_set(const struct boot_info *info, uint16_t options)
{
    return (info->options & options) == options;
}

/*
 * Address of the struct boot_info to hand to the next stage in a1,
 * 0 when this stage does not provide one.
 */
uintptr_t platform_atlantis_boot_info(void);
