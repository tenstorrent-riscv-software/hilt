/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 */

#include "image/uart_boot.h"
#include <drivers/uart_8250.h>
#include <errno.h>
#include <image/fit.h>
#include <image/fit_stream.h>
#include <image/simg.h>
#include <limits.h>
#include <memcopy32.h>
#include <stdio.h>
#include <ymodem.h>

struct uart_rx_ctx {
    uintptr_t uart;
    /* A SIMG is written straight to SRAM, at dest. */
    uint8_t *dest;
    size_t max_size;
    size_t received;
#ifdef ENABLE_FDT
    /* A FIT is written to where each of its images goes, as it arrives. */
    struct fit_stream fit;
    struct fit_stream_mem mem;
    const struct boot_image *image;
#endif
};

/* Wait for a first byte, then take what is in the FIFO. 0 means a timeout. */
static int ymodem_uart_read(void *ctx, uint8_t *buf, size_t len, unsigned timeout_ms)
{
    const struct uart_rx_ctx *rx = ctx;
    int n;

    n = uart_rx(rx->uart, buf, len, (uint64_t)timeout_ms * 1000);
    return n < 0 ? 0 : n;
}

static int ymodem_uart_write(void *ctx, const uint8_t *buf, size_t len)
{
    const struct uart_rx_ctx *rx = ctx;

    for (size_t i = 0; i < len; i++) {
        uart_tx(rx->uart, buf[i]);
    }
    return 0;
}

static int ymodem_sink_open(void *ctx, const char *name, long size)
{
    struct uart_rx_ctx *rx = ctx;

    (void)name;
    rx->received = 0;
    /* The size is -1 if the sender did not announce one. */
    return size > (long)rx->max_size;
}

static int ymodem_sink_write(void *ctx, const uint8_t *data, size_t len)
{
    struct uart_rx_ctx *rx = ctx;

    if (len > rx->max_size - rx->received) {
        return -ENOSPC;
    }
    memcopy32(rx->dest + rx->received, data, len);
    rx->received += len;
    return 0;
}

#ifdef ENABLE_FDT
static bool uart_range_ok(void *ctx, uint32_t addr, size_t size)
{
    const struct uart_rx_ctx *rx = ctx;

    /* Without a policy nothing is loaded: the NOR path may do without, this one may not. */
    return rx->image->load_ok && rx->image->load_ok(addr, size);
}

static void *uart_ptr(void *ctx, uint32_t addr)
{
    (void)ctx;
    return (void *)(uintptr_t)addr;
}

static int ymodem_fit_open(void *ctx, const char *name, long size)
{
    struct uart_rx_ctx *rx = ctx;

    (void)name;
    /* The size bounds the FIT, so it has to be known. */
    if (size < 0 || (size_t)size > rx->max_size) {
        return 1;
    }
    rx->mem = (struct fit_stream_mem){
        .ctx = rx,
        .range_ok = uart_range_ok,
        .ptr = uart_ptr,
    };
    rx->received = 0;
    fit_stream_init(&rx->fit, rx->image->name, (void *)rx->image->load_addr,
                    rx->image->fdt_max_size, (size_t)size, &rx->mem);
    return 0;
}

static int ymodem_fit_write(void *ctx, const uint8_t *data, size_t len)
{
    struct uart_rx_ctx *rx = ctx;
    int rc = fit_stream_write(&rx->fit, data, len);

    rx->received += len;
    return rc;
}
#else
static int ymodem_fit_open(void *ctx, const char *name, long size)
{
    (void)ctx;
    (void)name;
    (void)size;
    return 1;
}

static int ymodem_fit_write(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
    return -ENOTSUP;
}
#endif

static void ymodem_sink_close(void *ctx, int ok)
{
    (void)ctx;
    (void)ok;
}

/*
 * Receive a SIMG or a FIT sent over the console UART, which is also the boot
 * UART, with YMODEM, and check it. A SIMG is received straight to the image's
 * load address, in the SRAM that is free, so nothing is printed until the
 * transfer is over. A FIT's images are written to their own load addresses as
 * they arrive, once the FIT's FDT is in and has been checked.
 */
static int receive_image_uart(const struct boot_image *image, const struct uart_boot *cfg,
                              uint32_t *entry)
{
    struct uart_rx_ctx rx = {
        .uart = cfg->uart,
        .dest = (uint8_t *)image->load_addr,
        .max_size = image->max_size,
#ifdef ENABLE_FDT
        .image = image,
#endif
    };
    const ymodem_io_t io = {
        .ctx = &rx,
        .read = ymodem_uart_read,
        .write = ymodem_uart_write,
    };
    const ymodem_rx_t sink = {
        .ctx = &rx,
        .open = image->is_fit ? ymodem_fit_open : ymodem_sink_open,
        .write = image->is_fit ? ymodem_fit_write : ymodem_sink_write,
        .close = ymodem_sink_close,
    };
    /* Wait for the sender for as long as it takes. */
    const ymodem_opts_t opts = {
        .start_retries = UINT_MAX,
        .flags =
            YMODEM_OPT_NO_EMPTY_FILES | YMODEM_OPT_SINGLE_FILE | YMODEM_OPT_ACK_STALE_END,
    };
    int rc;

    printf("%s: waiting for the %s via Ymodem\n", image->name,
           image->is_fit ? "FIT" : "SIMG");
    uart_transmit_flush(cfg->uart);

    rc = ymodem_receive(&io, &sink, &opts);
    uart_transmit_flush(cfg->uart);
#ifdef ENABLE_FDT
    /* Why a FIT was refused is said now: the line was in use until here. */
    if (image->is_fit) {
        fit_stream_report(&rx.fit);
    }
#endif
    if (rc) {
        printf("%s: Ymodem receive failed: %s\n", image->name, ymodem_strerror(rc));
        return rc == YMODEM_ERR_TIMEOUT ? -ETIMEDOUT : -EIO;
    }
    printf("%s: received %u bytes\n", image->name, (unsigned)rx.received);

#ifdef ENABLE_FDT
    if (image->is_fit) {
        return fit_stream_finish(&rx.fit, entry);
    }
#endif
    return boot_image_check_simg(image, rx.received, entry);
}

/*
 * Take an image over the UART, and when what arrives is no good, wait for it
 * to be sent again, for as long as it takes to get a good one. Only what a
 * resend cannot fix is returned: an image that cannot be received here.
 */
int boot_image_load_uart(const struct boot_image *image, const struct uart_boot *cfg,
                         uint32_t *entry)
{
    int rc;

    if (image->is_fit) {
        if (!fit_enabled()) {
            return -ENOTSUP;
        }
    } else if (!cfg->simg) {
        /* Only the bootrom takes a SIMG over the UART; the stage ZSBL runs is that SIMG. */
        return -ENOTSUP;
    } else if (image->load_addr < cfg->sram_start ||
               image->max_size > cfg->sram_end - image->load_addr) {
        printf("%s: 0x%x bytes at 0x%08x is not in free SRAM\n", image->name,
               (unsigned)image->max_size, (unsigned)image->load_addr);
        return -EINVAL;
    }

    for (;;) {
        rc = receive_image_uart(image, cfg, entry);
        if (!rc) {
            /* The caller drops an entry outside the free SRAM and idles: ask again. */
            if (*entry >= cfg->sram_start && *entry < cfg->sram_end) {
                return 0;
            }
            printf("%s: entry point is missing or invalid\n", image->name);
            rc = -ENOEXEC;
        }
        printf("%s: failed with %d, send it again\n", image->name, rc);
    }
}
