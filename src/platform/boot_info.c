/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 */

#include <boot_info.h>
#include <platform/atlantis.h>
#include <platform/boot_settings.h>
#include <platform/clock.h>
#include <types.h>

/* The boot info handed to the runtime stage, see boot_info.h */
static struct boot_info boot_info;

uintptr_t platform_atlantis_boot_info(void)
{
    /* Only the boot stage hands a boot info on, to the runtime stage */
    if (platform_atlantis_is_bootrom()) {
        return 0;
    }

    boot_info = (struct boot_info){
        .magic = BOOT_INFO_MAGIC,
        .size = sizeof(boot_info),
        .version = BOOT_INFO_VERSION,
        .options = boot_settings_options(),
        .platform = boot_settings_platform(),
        .mtimer_frequency = mtimer_clock_frequency(boot_settings_frequency(), is_haps()),
        .uart_frequency = uart_clock_frequency(boot_settings_frequency(), is_haps()),
    };

    /* The CPL members are passed on only when the user set them */
    if (boot_settings_get_flag(BOOT_SETTINGS_FLAGS_OVERRIDE_CPL_CLUSTER_FUSE)) {
        boot_info.flags |= BOOT_INFO_FLAGS_CPL_CLUSTER_FUSE;
        boot_info.cpl_cluster_fuse = boot_settings_cpl_cluster_fuse();
    }
    if (boot_settings_get_flag(BOOT_SETTINGS_FLAGS_OVERRIDE_CPL_RESET_VECTOR)) {
        boot_info.flags |= BOOT_INFO_FLAGS_CPL_RESET_VECTOR;
        boot_info.cpl_reset_vector = boot_settings_cpl_reset_vector();
    }

    return (uintptr_t)&boot_info;
}
