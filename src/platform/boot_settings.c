/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 *
 * The boot settings HILT is built with, see boot_settings.h.
 */

#include <platform/boot_settings.h>
#include <platform/soc_mmr.h>

#if defined(BUILD_PLATFORM_HAPS_BOOT)
#define PLATFORM_TYPE PLATFORM_HAPS_BOOT
#elif defined(BUILD_PLATFORM_HAPS_PCIE)
#define PLATFORM_TYPE PLATFORM_HAPS_PCIE
#else
#define PLATFORM_TYPE PLATFORM_EVB
#endif

/* External reference clock in Hz of the platforms */
#define OSC_CLOCK_FREQUENCY_SILICON 24000000U /* 24 MHz */
#define OSC_CLOCK_FREQUENCY_HAPS    2500000U  /* 2.5 MHz */

/* The build can set the frequency. 0 is the default of the platform in use. */
#ifndef OSC_CLOCK_FREQUENCY
#define OSC_CLOCK_FREQUENCY 0U
#endif

/* Default to 9600 for now, will override based on efuse value */
#ifndef CONSOLE_BAUD
#define CONSOLE_BAUD 9600U
#endif

/*
 * Linked at RCPU_BOOT_SETTINGS_OFFSET in the image, see linker/hilt.ld.in.
 * HILT should read this table to determine settings to use and not depend on
 * compile time options. This table may be changed after building.
 */
/* clang-format off */
#define BOOT_SETTINGS_DEFAULTS {                \
    .magic     = BOOT_SETTINGS_MAGIC,           \
    .size      = sizeof(struct boot_settings),  \
    .version   = BOOT_SETTINGS_VERSION,         \
    .flags     = 0,                             \
    .platform  = PLATFORM_TYPE,                 \
    .baud      = CONSOLE_BAUD,                  \
    .frequency = OSC_CLOCK_FREQUENCY,           \
}

static const volatile struct boot_settings boot_settings
    __attribute__((section(".boot_settings"), used)) = BOOT_SETTINGS_DEFAULTS;
/* clang-format on */

static const volatile struct boot_settings default_settings = BOOT_SETTINGS_DEFAULTS;

bool boot_settings_valid(void)
{
    return boot_settings.magic == BOOT_SETTINGS_MAGIC &&
           boot_settings.version >= BOOT_SETTINGS_VERSION &&
           boot_settings.size >= sizeof(struct boot_settings) &&
           boot_settings.size <= BOOT_SETTINGS_RESERVED_SIZE;
}

/* The settings to use: those in the image, or the defaults if they are not valid */
static const volatile struct boot_settings *settings(void)
{
    return boot_settings_valid() ? &boot_settings : &default_settings;
}

uintptr_t platform_atlantis_boot_settings(void)
{
    return (uintptr_t)settings();
}

uint8_t boot_settings_platform(void)
{
    return settings()->platform;
}

bool boot_settings_get_flag(uint32_t flag)
{
    return (settings()->flags & flag) != 0;
}

bool boot_settings_get_option(uint16_t option)
{
    return (settings()->options & option) != 0;
}

uint16_t boot_settings_options(void)
{
    return settings()->options;
}

uint32_t boot_settings_frequency(void)
{
    uint32_t frequency = settings()->frequency;

    if (frequency)
        return frequency;

    /* Not set, use the platform defaults */
    return is_haps() ? OSC_CLOCK_FREQUENCY_HAPS : OSC_CLOCK_FREQUENCY_SILICON;
}

uint32_t boot_settings_baud(void)
{
    return settings()->baud;
}

uint64_t boot_settings_cpl_cluster_fuse(void)
{
    return settings()->cpl_cluster_fuse;
}

uint64_t boot_settings_cpl_reset_vector(void)
{
    return settings()->cpl_reset_vector;
}

const char *platform_atlantis_platform_name(void)
{
    switch (settings()->platform) {
    case PLATFORM_HAPS_BOOT:
        return "HAPS boot";
    case PLATFORM_HAPS_PCIE:
        return "HAPS PCIe";
    case PLATFORM_EVB:
        return "EVB";
    case PLATFORM_SLT:
        return "SLT";
    default:
        return "unknown";
    }
}

bool is_haps(void)
{
    return settings()->platform == PLATFORM_HAPS_BOOT ||
           settings()->platform == PLATFORM_HAPS_PCIE;
}

bool has_pcie(void)
{
    return settings()->platform != PLATFORM_HAPS_BOOT;
}

bool has_hsio(void)
{
    return settings()->platform != PLATFORM_HAPS_PCIE;
}

bool has_mm(void)
{
    return settings()->platform != PLATFORM_HAPS_PCIE;
}

bool has_otp(void)
{
    /* The HAPS PCIe model has no OTP controller */
    return settings()->platform != PLATFORM_HAPS_PCIE;
}

uint32_t get_boot_mode(void)
{
    uint32_t reg = soc_mmr_read(MMR_SOC_RCPU_BOOT_MODE);
    return (reg & SOC_RCPU_BOOT_MODE_BOOT_SEL_MASK) >> SOC_RCPU_BOOT_MODE_BOOT_SEL_SHIFT;
}

static uint32_t get_boot_cause(void)
{
    uint32_t reg = soc_mmr_read(MMR_SOC_RCPU_BOOT_MODE);
    return (reg & SOC_RCPU_BOOT_MODE_RESET_STATUS_MASK) >>
           SOC_RCPU_BOOT_MODE_RESET_STATUS_SHIFT;
}

const char *platform_atlantis_boot_mode_name(void)
{
    switch (get_boot_mode()) {
    case SOC_RCPU_BOOT_MODE_SEL_UART:
        return "UART";
    case SOC_RCPU_BOOT_MODE_SEL_NOR:
        return "NOR";
    case SOC_RCPU_BOOT_MODE_SEL_SD:
        return "SD";
    default:
        return "invalid";
    }
}

const char *platform_atlantis_boot_cause_name(void)
{
    switch (get_boot_cause()) {
    case SOC_RCPU_BOOT_MODE_STATUS_POR:
        return "power on";
    case SOC_RCPU_BOOT_MODE_STATUS_RESETN:
        return "external reset";
    case SOC_RCPU_BOOT_MODE_STATUS_WDT0:
        return "watchdog 0";
    case SOC_RCPU_BOOT_MODE_STATUS_WDT1:
        return "watchdog 1";
    case SOC_RCPU_BOOT_MODE_STATUS_GLOBAL_SOFT_RESET:
        return "global soft reset";
    case SOC_RCPU_BOOT_MODE_STATUS_RCPU_SOFT_RESET:
        return "RCPU soft reset";
    case SOC_RCPU_BOOT_MODE_STATUS_NDM_RESET:
        return "RCPU debug reset";
    default:
        return "unknown";
    }
}
