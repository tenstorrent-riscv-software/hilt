/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 *
 * Synopsys DW_apb_uart: a 16550 with 32-bit register stride and DesignWare
 * extensions (busy status, fractional baud divisor). The common 16550
 * setup and I/O live in uart_8250.c.
 */

#include <drivers/uart_8250.h>
#include <drivers/uart_dw_16550.h>
#include <errno.h>
#include <mmio.h>
#include <timer.h>
#include <types.h>
#include <util.h>

#define UART_DW_USR 0x7cu /* DW UART status register   */
#define UART_DW_DLF 0xc0u /* DW divisor latch fraction */

#define UART_DW_USR_BUSY BIT(0) /* DW UART busy */

static int wait_busy(unsigned long base)
{
    uint64_t timeout;

    timeout_start(&timeout, UART_POLL_TIMEOUT_US);
    while (mmio_read8(base + UART_DW_USR) & UART_DW_USR_BUSY) {
        if (timeout_expired(&timeout)) {
            return -ETIMEDOUT;
        }
    }

    return 0;
}

/* Write the line control register, which the controller ignores while busy. */
static int write_lcr(unsigned long base, uint8_t lcr)
{
    uint64_t timeout;
    int rc;

    timeout_start(&timeout, UART_POLL_TIMEOUT_US);
    for (;;) {
        rc = wait_busy(base);
        if (rc) {
            return rc;
        }
        mmio_write8(base + UART_LCR, lcr);
        /* Check that the write stuck */
        if (mmio_read8(base + UART_LCR) == lcr) {
            return 0;
        }
        if (timeout_expired(&timeout)) {
            return -ETIMEDOUT;
        }
    }
}

/*
 * The standard baud rate that baud is meant to be, or 0 if it is not near one.
 * A divisor seldom gives a rate exactly, least of all a small one with no
 * fractional part, so take the standard rate within 10%. No two are so close.
 */
static unsigned int standard_baud(unsigned int baud)
{
    static const unsigned int rates[] = { 9600,   19200,  38400,  57600,
                                          115200, 230400, 460800, 921600 };

    for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        unsigned int diff = baud > rates[i] ? baud - rates[i] : rates[i] - baud;

        if (diff * 10 <= rates[i]) {
            return rates[i];
        }
    }
    return 0;
}

unsigned int uart_dw_16550_get_baud(unsigned long base, uint64_t clock_freq)
{
    uint8_t dlf_bits, dlf, lcr;
    unsigned int shift;
    uint32_t ratio;

    uart_transmit_flush(base);
    if (wait_busy(base)) {
        return 0;
    }

    /* The width of the fractional divisor, found as uart_dw_16550_init() does */
    dlf = mmio_read8(base + UART_DW_DLF);
    mmio_write8(base + UART_DW_DLF, 0xff);
    dlf_bits = mmio_read8(base + UART_DW_DLF);
    mmio_write8(base + UART_DW_DLF, dlf);
    if (dlf_bits == 0x3f) {
        shift = 6;
    } else if (dlf_bits == 0xf) {
        shift = 4;
    } else {
        shift = 0;
        dlf = 0;
    }

    /* The divisor is only readable with the divisor latch access bit set */
    lcr = mmio_read8(base + UART_LCR) & (uint8_t)~UART_LCR_DLAB;
    if (write_lcr(base, lcr | UART_LCR_DLAB)) {
        return 0;
    }
    ratio = mmio_read8(base + UART_BRDL) | ((uint32_t)mmio_read8(base + UART_BRDH) << 8);
    if (write_lcr(base, lcr)) {
        return 0;
    }

    /* The baud rate is the clock over 16 times the divisor, fraction included */
    ratio = (ratio << shift) | dlf;
    if (!ratio) {
        return 0;
    }
    return standard_baud((unsigned int)(((clock_freq << shift) + 8 * (uint64_t)ratio) /
                                        (16 * (uint64_t)ratio)));
}

int uart_dw_16550_init(unsigned long base, uint64_t clock_freq, unsigned int baud)
{
    uint8_t dlf_bits, old_dlf;
    uint64_t ratio;
    uint64_t divisor;
    uint8_t fract;
    int rc;

    if (baud == 0) {
        return -EINVAL;
    }

    /*
     * Designware controller requires UART busy to clear otherwise
     * UART_LCR and divisor writes can be ignored.
     */
    uart_transmit_flush(base);

    /* Detect and set DesignWare DLF */
    rc = wait_busy(base);
    if (rc) {
        return rc;
    }
    old_dlf = mmio_read8(base + UART_DW_DLF);
    mmio_write8(base + UART_DW_DLF, 0xff);
    dlf_bits = mmio_read8(base + UART_DW_DLF);

    /* Use ~round-nearest division instead of truncating */
    if (dlf_bits == 0x3f) {
        /* 6-bit fractional divisor case */
        ratio = ((clock_freq << 2) + (baud / 2)) / baud;
        divisor = ratio >> 6;
        fract = ratio & 0x3f;
    } else {
        ratio = (clock_freq + (baud / 2)) / baud;
        if (dlf_bits == 0xf) {
            divisor = ratio >> 4;
            fract = ratio & 0xf;
        } else {
            divisor = (ratio + 8) >> 4;
            fract = 0;
        }
    }

    /*
     * The divisor latch is 16 bits. Reject a divisor that does not fit, or
     * that is 0, instead of programming a truncated one: the reference clock
     * is too fast or too slow for this baud rate. Leave the UART as it was.
     */
    if (divisor == 0 || divisor > 0xffffU) {
        mmio_write8(base + UART_DW_DLF, old_dlf);
        return -ERANGE;
    }

    /* Divisor latch access */
    rc = write_lcr(base, UART_LCR_DLAB);
    if (rc) {
        return rc;
    }

    /* Fractional divisor, then the common 16550 setup programs the rest */
    mmio_write8(base + UART_DW_DLF, fract);
    uart_8250_init(base, (uint16_t)divisor);

    return 0;
}
