/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Atlantis pin control. See platform/pins.h for the pins.
 */
#pragma once

#include <types.h>

/* Set up the pins of UART0 */
void pinctrl_uart0_init(uint32_t base);

/* Set up the pins of the UARTs, the I2C buses and the RCPU and Ascalon JTAG. */
void pinctrl_init(uint32_t base);
