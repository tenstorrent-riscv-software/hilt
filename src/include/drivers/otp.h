/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Driver for the Atlantis OTP controller. The controller loads a copy of some
 * of the fuses into its shadow registers when it leaves reset, and those are
 * read here.
 */

#pragma once

#include <types.h>

/* The shadow registers */
#define OTP_SECURE_BOOT_EN 0x54U
#define OTP_BOOT_OPTION    0x60U

struct otp {
    uintptr_t base;
    bool ready; /* the shadow registers hold the fuses */
};

/*
 * Set up the OTP controller at the given base address. The controller must already be
 * clocked at, clk_hz, and out of reset. This updates the otp_timing registers and enables
 * auto-refresh. This must be called whenever the OTP clock source is called.
 *
 * The maximum frequency that will stay within the timing ranges is 511MHz. A frequency
 * greater than 511MHz will still program the OTP timing clamped to the highest allowed
 * value. It will return an -ERANGE error.
 */
int otp_init(struct otp *otp, uintptr_t base, uint32_t clk_hz);

/*
 * Disable auto-refresh of the shadow registers. Auto-refresh is enabled by default at
 * power on. This should be done prior to changing the clock source of the OTP controller.
 */
void otp_refresh_disable(struct otp *otp, uintptr_t base);

/*
 * Read shadow register reg, one of the offsets above, into *val. -ENODEV if
 * otp_init() has not succeeded on otp.
 */
int otp_read_shadow(const struct otp *otp, unsigned int reg, uint32_t *val);
