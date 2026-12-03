/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 */

#include <types.h>
#include <errno.h>
#include <mmio.h>
#include <platform/pinctrl.h>

/* The first register of the block, OSC_CFG, is not in use */
#define IO_BANK_BASE 0x004u
#define IO_BANK_SIZE 0x020u

/* Registers of a bank */
#define IO_PIN_FUNC_SEL 0x00u /* 0: primary function, 1: alternate function */
#define IO_PIN_PU_CTRL  0x10u /* pull up enable */
#define IO_PIN_PD_CTRL  0x14u /* pull down enable */

static bool pin_valid(unsigned int pin)
{
    return (pin_bank(pin) < PIN_BANKS);
}

/* Set or clear the bit of a pin in one of the registers of its bank */
static void pin_update(uint32_t base, unsigned int pin, unsigned int reg, bool set)
{
    uintptr_t addr = base + IO_BANK_BASE + pin_bank(pin) * IO_BANK_SIZE + reg;
    uint32_t bit = 1u << pin_bit(pin);
    uint32_t val = mmio_read32(addr);

    mmio_write32(addr, set ? val | bit : val & ~bit);
}

static int pin_set_bias(uint32_t base, unsigned int pin, enum pin_bias bias)
{
    /* Never enable both pulls: take the old one off before the new one on */
    switch (bias) {
    case PIN_BIAS_DISABLE:
        pin_update(base, pin, IO_PIN_PU_CTRL, false);
        pin_update(base, pin, IO_PIN_PD_CTRL, false);
        break;
    case PIN_BIAS_PULL_UP:
        pin_update(base, pin, IO_PIN_PD_CTRL, false);
        pin_update(base, pin, IO_PIN_PU_CTRL, true);
        break;
    case PIN_BIAS_PULL_DOWN:
        pin_update(base, pin, IO_PIN_PU_CTRL, false);
        pin_update(base, pin, IO_PIN_PD_CTRL, true);
        break;
    default:
        return -EINVAL;
    }

    return 0;
}

int pinctrl_configure(uint32_t base, const struct pin_config *configs, size_t count)
{
    size_t i;
    int rc;

    for (i = 0; i < count; i++) {
        if (!pin_valid(configs[i].pin))
            return -EINVAL;

        rc = pin_set_bias(base, configs[i].pin, configs[i].bias);
        if (rc)
            return rc;

        /* Select the primary function, the one the pin is named after */
        pin_update(base, configs[i].pin, IO_PIN_FUNC_SEL, false);
    }

    return 0;
}
