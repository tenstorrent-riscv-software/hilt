/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Access to the Atlantis OTP controller's shadow registers, see otp.h.
 */

#include <errno.h>
#include <mmio.h>
#include <platform/otp.h>
#include <timer.h>

#define OTP_READY_TIMEOUT_US 100000

static uint32_t otp_read(unsigned int reg)
{
    return mmio_read32(OTP_BASE + reg);
}

/*
 * Wait for the controller to finish loading the shadow registers, which it
 * starts when it leaves reset. -ETIMEDOUT if it does not.
 */
static int otp_wait_ready(void)
{
    const uint32_t ready = OTP_STATUS_RDY | OTP_STATUS_COMP_AUTODW;
    uint64_t timeout;

    timeout_start(&timeout, OTP_READY_TIMEOUT_US);
    while ((otp_read(OTP_STATUS) & ready) != ready) {
        if (timeout_expired(&timeout)) {
            return -ETIMEDOUT;
        }
    }

    return 0;
}

static enum {
    OTP_UNKNOWN,
    OTP_READY,
    OTP_FAILED,
} otp_state;

/*
 * Whether the shadow registers can be read. The wait is done on the first
 * call and its result kept, so a controller that never becomes ready costs
 * the timeout only once.
 */
static bool otp_ready(void)
{
    if (otp_state == OTP_UNKNOWN) {
        otp_state = otp_wait_ready() ? OTP_FAILED : OTP_READY;
    }
    return otp_state == OTP_READY;
}

bool otp_secure_boot_enabled(void)
{
    /* Fail closed: fuses that cannot be read may have secure boot enabled */
    if (!otp_ready()) {
        return true;
    }
    return otp_read(OTP_SECURE_BOOT_EN) != OTP_SECURE_BOOT_EN_OFF;
}

bool otp_boot_option(uint32_t option)
{
    if (!otp_ready()) {
        return false;
    }
    return (otp_read(OTP_BOOT_OPTION) & option) != 0;
}
