/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Boot info is a table populated by HILT which is passed to the next stage. It
 * contains information about how the system was booted.
 *
 * A definition of this table also exists in Tang, the RCPU runtime application.
 */

#ifndef __BOOT_INFO_H__
#define __BOOT_INFO_H__

#include <stddef.h>
#include <stdint.h>

#define BOOT_INFO_MAGIC   0x464E4942u /* "BINF" */
#define BOOT_INFO_VERSION 1u

#define BOOT_INFO_FLAGS_CPL_CLUSTER_FUSE (1u << 0)
#define BOOT_INFO_FLAGS_CPL_RESET_VECTOR (1u << 1)

#define BOOT_OPTIONS_SRAM_BOOT       (1u << 0) /* Ascalon boots from SRAM, not DDR */
#define BOOT_OPTIONS_NO_DDR_TRAINING (1u << 1) /* DDR training is not run */
#define BOOT_OPTIONS_NO_WATCHDOG     (1u << 2) /* the watchdogs are not started */

/*
 * Little-endian, naturally aligned, no implicit padding. A member never moves
 * or changes meaning: a new one is added at the end, an optional one with
 * the next free flag, and size tells the reader whether it is there.
 */
struct boot_info {
    uint32_t magic;            /* 0x00: BOOT_INFO_MAGIC */
    uint16_t size;             /* 0x04: bytes of this struct that are filled in */
    uint16_t version;          /* 0x06: BOOT_INFO_VERSION */
    uint16_t options;          /* 0x08: BOOT_OPTIONS_* */
    uint16_t reserved;         /* 0x0a: zero */
    uint32_t flags;            /* 0x0c: BOOT_INFO_FLAGS_* */
    uint32_t mtimer_frequency; /* 0x10: rate of the RCPU machine timer in Hz */
    uint32_t lsio_frequency;   /* 0x14: rate of the LSIO peripheral clock in Hz */
    uint64_t cpl_cluster_fuse; /* 0x18: optional, the CPL's cluster fuse word */
    uint64_t cpl_reset_vector; /* 0x20: optional, where the Ascalon cores start */
};

_Static_assert(offsetof(struct boot_info, options) == 0x08, "boot_info layout");
_Static_assert(offsetof(struct boot_info, flags) == 0x0c, "boot_info layout");
_Static_assert(offsetof(struct boot_info, mtimer_frequency) == 0x10, "boot_info layout");
_Static_assert(offsetof(struct boot_info, lsio_frequency) == 0x14, "boot_info layout");
_Static_assert(offsetof(struct boot_info, cpl_cluster_fuse) == 0x18, "boot_info layout");
_Static_assert(offsetof(struct boot_info, cpl_reset_vector) == 0x20, "boot_info layout");
_Static_assert(sizeof(struct boot_info) == 0x28, "boot_info layout");

#endif /* __BOOT_INFO_H__ */
