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

/* Periodic reload of the shadows of non-secure bytes 0-3 from the fuses */
#define OTP_REFRESH_CTRL    0x28U
#define OTP_REFRESH_CTRL_EN BIT(0)

/*
 * Timing of the fuse macro's reset, read and program signals, each field a
 * count of OTP clock cycles.
 */
#define OTP_RST_PARAM  0x80U
#define OTP_RD_PARAM   0x88U
#define OTP_PRG_PARAM0 0x8cU
#define OTP_PRG_PARAM1 0x90U
#define OTP_PRG_PARAM2 0x94U
#define OTP_PRG_PARAM3 0x98U

/* tPGMDD in OTP_PRG_PARAM2 is a fixed count, not a time */
#define OTP_PRG_PARAM2_TPGMDD (0x2U << 26)

#define OTP_READY_TIMEOUT_US 100000

/* A field of a timing register, and the least time it has to cover */
struct otp_timing {
    uint8_t reg;
    uint8_t shift;
    uint16_t max; /* the largest count the field holds */
    uint16_t ns;
};

static const struct otp_timing otp_timings[] = {
    { OTP_RST_PARAM, 0, 0x1ff, 1000 }, /* tCSRST */
    { OTP_RST_PARAM, 9, 0xf, 20 },     /* tRW */

    { OTP_RD_PARAM, 0, 0x3f, 45 },     /* tACC */
    { OTP_RD_PARAM, 6, 0xf, 20 },      /* tREW */
    { OTP_RD_PARAM, 10, 0x7f, 45 },    /* tRWH */
    { OTP_RD_PARAM, 17, 0x1ff, 1000 }, /* tRS */

    { OTP_PRG_PARAM0, 0, 0xf, 25 },   /* tAS */
    { OTP_PRG_PARAM0, 4, 0xf, 20 },   /* tDS */
    { OTP_PRG_PARAM0, 8, 0xf, 20 },   /* tDLES */
    { OTP_PRG_PARAM0, 12, 0xf, 20 },  /* tWWL */
    { OTP_PRG_PARAM0, 16, 0x1f, 50 }, /* tWWH */
    { OTP_PRG_PARAM0, 21, 0xf, 20 },  /* tDLEH */
    { OTP_PRG_PARAM0, 25, 0xf, 20 },  /* tDH */

    { OTP_PRG_PARAM1, 0, 0x3ff, 1000 },  /* tPES */
    { OTP_PRG_PARAM1, 10, 0x7ff, 1000 }, /* tCPS */
    { OTP_PRG_PARAM1, 21, 0x7ff, 1000 }, /* tCPH */

    { OTP_PRG_PARAM2, 0, 0xfff, 5000 }, /* tPW */
    { OTP_PRG_PARAM2, 12, 0x3ff, 45 },  /* tPEH */
    { OTP_PRG_PARAM2, 22, 0xf, 20 },    /* tDPD */

    { OTP_PRG_PARAM3, 0, 0x7f, 100 }, /* tPGMAS */
};

static uint32_t otp_read(const struct otp *otp, unsigned int reg)
{
    return mmio_read32(otp->base + reg);
}

static void otp_write(const struct otp *otp, unsigned int reg, uint32_t val)
{
    mmio_write32(otp->base + reg, val);
}

static void otp_set_refresh(const struct otp *otp, bool enable)
{
    uint32_t val = otp_read(otp, OTP_REFRESH_CTRL);

    if (enable) {
        val |= OTP_REFRESH_CTRL_EN;
    } else {
        val &= ~OTP_REFRESH_CTRL_EN;
    }
    otp_write(otp, OTP_REFRESH_CTRL, val);
}

void otp_refresh_disable(struct otp *otp, uintptr_t base)
{
    otp->base = base;
    otp->ready = false;
    otp_set_refresh(otp, false);
}

/*
 * The number of clock cycles that cover a given time. If the calucated cycle is out of
 * range clamp to the max cycle.
 *
 * Return error if the given time is greater than the max value the register holds at the
 * given frequency.
 */
static int otp_timing_cycles(uint32_t ns, uint32_t clk_hz, uint32_t max, uint32_t *cycles)
{
    uint64_t c = ((uint64_t)ns * clk_hz + 999999999U) / 1000000000U;

    if (c > max) {
        *cycles = max;
        return -ERANGE;
    }
    *cycles = c;
    return 0;
}

/*
 * The reset values of the OTP timing registers assume 24MHz clock. If the OTP clock (RCPU
 * PLL div2 output) is changed, the timing needs to be calculated. The maximum OTP clock
 * frequency that will stay within the timing ranges is 511MHz.
 *
 * Return error if clk_hz is out of range, the timing will still be updated but clamped to
 * the maximum allowed value.
 */
static int otp_set_timing(const struct otp *otp, uint32_t clk_hz)
{
    const size_t count = sizeof(otp_timings) / sizeof(otp_timings[0]);
    uint32_t val = 0, cycles = 0;
    int rc = 0;

    /* The table has the fields of a register together: write each when done. */
    for (size_t i = 0; i < count; i++) {
        const struct otp_timing *t = &otp_timings[i];

        /*
         * otp_timing_cycles returns a clamped value if the timing is out of range.
         * Continue with the clamped value since leaving timing for a slower clock gives
         * pulses that are too short at the faster speed. It is better to get as close to
         * the actual speed as possible.
         */
        if (otp_timing_cycles(t->ns, clk_hz, t->max, &cycles)) {
            rc = -ERANGE;
        }
        val |= cycles << t->shift;
        if (i + 1 < count && otp_timings[i + 1].reg == t->reg) {
            continue;
        }
        if (t->reg == OTP_PRG_PARAM2) {
            val |= OTP_PRG_PARAM2_TPGMDD;
        }
        otp_write(otp, t->reg, val);
        val = 0;
    }
    return rc;
}

int otp_init(struct otp *otp, uintptr_t base, uint32_t clk_hz)
{
    const uint32_t ready = OTP_STATUS_RDY | OTP_STATUS_COMP_AUTODW;
    uint64_t timeout;
    int rc;

    otp->base = base;
    otp->ready = false;

    if (!clk_hz) {
        return -EINVAL;
    }

    timeout_start(&timeout, OTP_READY_TIMEOUT_US);
    while ((otp_read(otp, OTP_STATUS) & ready) != ready) {
        if (timeout_expired(&timeout)) {
            return -ETIMEDOUT;
        }
    }

    rc = otp_set_timing(otp, clk_hz);
    if (rc) {
        return rc;
    }

    /* Enable auto-refresh now that the timing is updated. */
    otp_set_refresh(otp, true);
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
