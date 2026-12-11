/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * The Atlantis OTP controller's shadow registers, which hold the copy of some
 * of the fuses that the controller loads when it leaves reset.
 */

#pragma once

#include <types.h>
#include <util.h>

#define OTP_BASE 0x50000000U

#define OTP_STATUS             0x20U
#define OTP_STATUS_RDY         BIT(0)
#define OTP_STATUS_COMP_AUTODW BIT(1) /* power on load of the fuses is complete */

/*
 * Holds OTP_SECURE_BOOT_EN_OFF while the secure boot enable fuses are
 * unprogrammed.
 */
#define OTP_SECURE_BOOT_EN     0x54U
#define OTP_SECURE_BOOT_EN_OFF 0x55aa5a5aU

/* The layout of the boot option word */
#define OTP_BOOT_OPTION                      0x60U
#define OTP_BOOT_OPTION_SD_HIGH_SPEED        BIT(0)
#define OTP_BOOT_OPTION_SECURE_BOOT_ENHANCED BIT(1)
#define OTP_BOOT_OPTION_REDUCE_BOOT_LOG      BIT(2)
#define OTP_BOOT_OPTION_RCPU_FULL_SPEED      BIT(3)
#define OTP_BOOT_OPTION_UART_FULL_SPEED      BIT(4)
#define OTP_BOOT_OPTION_RCPU_DCACHE          BIT(5)

/*
 * The controller loads the shadow registers when it leaves reset. The first
 * of these to be called waits for that load to finish, so the controller has
 * to be out of reset by then. If the load does not finish, every later call
 * returns the value given below for fuses that cannot be read.
 */

/*
 * Whether the fuses restrict the device to secure boot. True if the fuses
 * cannot be read.
 */
bool otp_secure_boot_enabled(void);

/*
 * Whether a boot option, one of OTP_BOOT_OPTION_*, is set in the fuses. False
 * if the fuses cannot be read.
 */
bool otp_boot_option(uint32_t option);
