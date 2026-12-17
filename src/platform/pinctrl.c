/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 */

#include <mmio.h>
#include <platform/pinctrl.h>
#include <platform/pins.h>
#include <types.h>
#include <util.h>

/* Each bank of 32 pins has one register of each kind, with one bit per pin */
#define IO_PIN_FUNC_SEL(bank) (0x04u + (bank) * 0x20u) /* 0: primary function */
#define IO_PIN_PU_CTRL(bank)  (0x14u + (bank) * 0x20u) /* 1: pull up */
#define IO_PIN_PD_CTRL(bank)  (0x18u + (bank) * 0x20u) /* 1: pull down */

/* Bank 1 */
#define UART_PINS                                                                  \
    (PIN_MASK(PIN_UART0_TXD) | PIN_MASK(PIN_UART0_RXD) | PIN_MASK(PIN_UART1_TXD) | \
     PIN_MASK(PIN_UART1_RXD) | PIN_MASK(PIN_UART2_TXD) | PIN_MASK(PIN_UART2_RXD) | \
     PIN_MASK(PIN_UART3_TXD) | PIN_MASK(PIN_UART3_RXD) | PIN_MASK(PIN_UART4_TXD) | \
     PIN_MASK(PIN_UART4_RXD))

/* Bank 0 */
#define I2C_PINS_BANK0                                                               \
    (PIN_MASK(PIN_I2C0_SDA) | PIN_MASK(PIN_I2C0_SCL) | PIN_MASK(PIN_I2C0_SMBSUS) |   \
     PIN_MASK(PIN_I2C0_SMBALERT) | PIN_MASK(PIN_I2C1_SDA) | PIN_MASK(PIN_I2C1_SCL) | \
     PIN_MASK(PIN_I2C2_SDA) | PIN_MASK(PIN_I2C2_SCL) | PIN_MASK(PIN_I2C3_SCL))

/* Bank 1 */
#define I2C_PINS_BANK1 \
    (PIN_MASK(PIN_I2C3_SDA) | PIN_MASK(PIN_I2C4_SDA) | PIN_MASK(PIN_I2C4_SCL))

/* Bank 0 */
#define JTAG_PINS                                                               \
    (PIN_MASK(PIN_JTAG_TCK) | PIN_MASK(PIN_JTAG_TMS) | PIN_MASK(PIN_JTAG_TDI) | \
     PIN_MASK(PIN_JTAG_TDO) | PIN_MASK(PIN_JTAG_TRSTN))
#define JTAG_PULL_UP \
    (PIN_MASK(PIN_JTAG_TMS) | PIN_MASK(PIN_JTAG_TDI) | PIN_MASK(PIN_JTAG_TRSTN))
#define JTAG_PULL_DOWN PIN_MASK(PIN_JTAG_TCK)

/* Bank 4 */
#define ASC_JTAG_PINS                                                                 \
    (PIN_MASK(PIN_ASC_JTGTCK) | PIN_MASK(PIN_ASC_JTGTMS) | PIN_MASK(PIN_ASC_JTGTDI) | \
     PIN_MASK(PIN_ASC_JTGTDO) | PIN_MASK(PIN_ASC_JTGTRSTN))
#define ASC_JTAG_PULL_UP \
    (PIN_MASK(PIN_ASC_JTGTMS) | PIN_MASK(PIN_ASC_JTGTDI) | PIN_MASK(PIN_ASC_JTGTRSTN))
#define ASC_JTAG_PULL_DOWN PIN_MASK(PIN_ASC_JTGTCK)

/* Configure UART0 early in boot since it is the console */
#define UART0_PINS (PIN_MASK(PIN_UART0_TXD) | PIN_MASK(PIN_UART0_RXD))

/* Set the bits of pins in a register to value, and leave the other pins alone */
static void pins_write(uintptr_t reg, uint32_t pins, uint32_t value)
{
    mmio_write32(reg, (mmio_read32(reg) & ~pins) | (value & pins));
}

void pinctrl_uart0_init(uint32_t base)
{
    /* UART0: pulled up */
    pins_write(base + IO_PIN_FUNC_SEL(1), UART0_PINS, 0);
    pins_write(base + IO_PIN_PD_CTRL(1), UART0_PINS, 0);
    pins_write(base + IO_PIN_PU_CTRL(1), UART0_PINS, UART0_PINS);
}

void pinctrl_init(uint32_t base)
{
    /* UARTs: pulled up */
    pins_write(base + IO_PIN_FUNC_SEL(1), UART_PINS, 0);
    pins_write(base + IO_PIN_PD_CTRL(1), UART_PINS, 0);
    pins_write(base + IO_PIN_PU_CTRL(1), UART_PINS, UART_PINS);

    /* I2C buses: pulled up */
    pins_write(base + IO_PIN_FUNC_SEL(0), I2C_PINS_BANK0, 0);
    pins_write(base + IO_PIN_FUNC_SEL(1), I2C_PINS_BANK1, 0);
    pins_write(base + IO_PIN_PD_CTRL(0), I2C_PINS_BANK0, 0);
    pins_write(base + IO_PIN_PD_CTRL(1), I2C_PINS_BANK1, 0);
    pins_write(base + IO_PIN_PU_CTRL(0), I2C_PINS_BANK0, I2C_PINS_BANK0);
    pins_write(base + IO_PIN_PU_CTRL(1), I2C_PINS_BANK1, I2C_PINS_BANK1);

    /*
     * RCPU JTAG: TCK pulled down, TDO no pull, the rest up. The current
    board design incorrectly pulls the TCK pin high. The board should be fixed.
    */

    pins_write(base + IO_PIN_FUNC_SEL(0), JTAG_PINS, 0);
    pins_write(base + IO_PIN_PU_CTRL(0), JTAG_PINS, JTAG_PULL_UP);
    pins_write(base + IO_PIN_PD_CTRL(0), JTAG_PINS, JTAG_PULL_DOWN);

    /* Ascalon JTAG: the same as the RCPU JTAG */
    pins_write(base + IO_PIN_FUNC_SEL(4), ASC_JTAG_PINS, 0);
    pins_write(base + IO_PIN_PU_CTRL(4), ASC_JTAG_PINS, ASC_JTAG_PULL_UP);
    pins_write(base + IO_PIN_PD_CTRL(4), ASC_JTAG_PINS, ASC_JTAG_PULL_DOWN);
}
