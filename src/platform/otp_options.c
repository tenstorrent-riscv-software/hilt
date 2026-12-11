/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * The options HILT takes from the Atlantis fuses, see otp_options.h.
 */

#include <platform/otp_options.h>

bool otp_secure_boot_enabled(const struct otp *otp)
{
    uint32_t val;

    /* Fail closed: fuses that cannot be read may have secure boot enabled */
    if (otp_read_shadow(otp, OTP_SECURE_BOOT_EN, &val)) {
        return true;
    }
    return val != OTP_SECURE_BOOT_EN_OFF;
}

bool otp_boot_option(const struct otp *otp, uint32_t option)
{
    uint32_t val;

    if (otp_read_shadow(otp, OTP_BOOT_OPTION, &val)) {
        return false;
    }
    return (val & option) != 0;
}
