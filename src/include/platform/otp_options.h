/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * The options HILT takes from the Atlantis fuses, read from the OTP
 * controller's shadow registers.
 */

#pragma once

#include <drivers/otp.h>
#include <types.h>
#include <util.h>

#define OTP_BASE 0x50000000U

/*
 * The secure boot enable word holds this while the secure boot enable fuses
 * are unprogrammed.
 */
#define OTP_SECURE_BOOT_EN_OFF 0x55aa5a5aU

/* The layout of the boot option word */
#define OTP_BOOT_OPTION_SD_HIGH_SPEED        BIT(0)
#define OTP_BOOT_OPTION_SECURE_BOOT_ENHANCED BIT(1)
#define OTP_BOOT_OPTION_REDUCE_BOOT_LOG      BIT(2)
#define OTP_BOOT_OPTION_RCPU_FULL_SPEED      BIT(3)
#define OTP_BOOT_OPTION_UART_FULL_SPEED      BIT(4)
#define OTP_BOOT_OPTION_RCPU_DCACHE          BIT(5)

/*
 * Whether the fuses restrict the device to secure boot. True if the fuses
 * cannot be read.
 */
bool otp_secure_boot_enabled(const struct otp *otp);

/*
 * Whether a boot option, one of OTP_BOOT_OPTION_*, is set in the fuses. False
 * if the fuses cannot be read.
 */
bool otp_boot_option(const struct otp *otp, uint32_t option);
