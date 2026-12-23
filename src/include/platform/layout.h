/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 *
 * Definitions of the layout of boot media and destination memory.
 */

#ifndef __LAYOUT_H__
#define __LAYOUT_H__

#define HILT_BOOT_NOR_OFFSET 0x10000
#define HILT_BOOT_LOAD_ADDR  0x20100000
#define HILT_BOOT_MAX_SIZE   0x10000

/* Offset of the settings map passed to the runtime, in the HILT boot image */
#define RCPU_BOOT_SETTINGS_OFFSET 0x400

/*
 * This just selects somewhat sensible nor offsets. These will change once the
 * layout is finialized.
 */
#define PLATFORM_FW_NOR_OFFSET 0x40000
#define PLATFORM_FW_MAX_SIZE   0xc0000

/* The RCPU's view of the CPL SRAM, which platform firmware images may load to */
#define CPL_SRAM_BASE 0xa2140000
#define CPL_SRAM_SIZE 0x10000

/*
 * Entry of the RCPU runtime, past the 512-byte SIMG header at the start of
 * its window in RCPU SRAM. This is not used when the RCPU runtime is loaded from a FIT.
 * Only used when loading images is bypassed.
 * are already in memory.
 */
#define RCPU_RUNTIME_ENTRY 0x20140200

#define U_BOOT_ENV_OFFSET   0x20000
#define U_BOOT_ENV_MAX_SIZE 0x20000

#define ASCALON_FW_NOR_OFFSET 0x100000
#define ASCALON_FW_MAX_SIZE   0x600000

/*
 * An SD card has a GPT, with these partitions in this order. The mask ROM does
 * not go by the name: it loads the HILT boot stage from the first partition.
 * The U-Boot environment is before the FITs, so that their partitions can grow
 * without moving it. The partitions are made MAX_SIZE long.
 */
#define HILT_BOOT_SD_PARTITION   "hilt"
#define U_BOOT_ENV_SD_PARTITION  "u-boot-env"
#define PLATFORM_FW_SD_PARTITION "platform-fw"
#define ASCALON_FW_SD_PARTITION  "ascalon-fw"

#endif /* __LAYOUT_H__ */
