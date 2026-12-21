/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Driver for the Atlantis OTP controller, see drivers/otp.h.
 */

#include <drivers/otp.h>
#include <errno.h>
#include <mmio.h>
#include <timer.h>
#include <util.h>

#define OTP_STATUS             0x20U
#define OTP_STATUS_RDY         BIT(0)
#define OTP_STATUS_COMP_AUTODW BIT(1) /* power on load of the fuses is complete */

#define OTP_READY_TIMEOUT_US 100000

static uint32_t otp_read(const struct otp *otp, unsigned int reg)
{
    return mmio_read32(otp->base + reg);
}

int otp_init(struct otp *otp, uintptr_t base)
{
    const uint32_t ready = OTP_STATUS_RDY | OTP_STATUS_COMP_AUTODW;
    uint64_t timeout;

    otp->base = base;
    otp->ready = false;

    timeout_start(&timeout, OTP_READY_TIMEOUT_US);
    while ((otp_read(otp, OTP_STATUS) & ready) != ready) {
        if (timeout_expired(&timeout)) {
            return -ETIMEDOUT;
        }
    }

    otp->ready = true;
    return 0;
}

int otp_read_shadow(const struct otp *otp, unsigned int reg, uint32_t *val)
{
    if (!otp->ready) {
        return -ENODEV;
    }

    *val = otp_read(otp, reg);
    return 0;
}
