/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 *
 * Atlantis pin control functions. See src/include/platform/pin.h for pin
 * defition.
 */

#ifndef __PLATFORM_PINCTRL_H__
#define __PLATFORM_PINCTRL_H__

#include <types.h>
#include <platform/pins.h>

enum pin_bias {
    PIN_BIAS_DISABLE,
    PIN_BIAS_PULL_UP,
    PIN_BIAS_PULL_DOWN,
};

struct pin_config {
    uint16_t pin;
    uint8_t bias;
};

/*
 * Configure a list of pin_configs on the IO control block at base
 *
 * Pins have a primary function and aux function. This configures all pins in
 * the pin_config to their primary function and set's their bias.
 */
int pinctrl_configure(uint32_t base, const struct pin_config *configs, size_t count);

#endif /* __PLATFORM_PINCTRL_H__ */
