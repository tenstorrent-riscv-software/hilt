/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 *
 * Take an image over a UART with YMODEM: the SIMG of the bootrom's next stage,
 * or the FIT of platform firmware, which is written to where its images go as
 * it arrives (see fit_stream.h).
 */

#pragma once

#include <image/boot_image.h>
#include <types.h>

/* What the platform says about where and how images are taken. */
struct uart_boot {
    /* The base of the UART the images are sent to. It is also the console. */
    uintptr_t uart;
    /* The SRAM an image may be received to, and may start running in: [start, end) */
    uintptr_t sram_start;
    uintptr_t sram_end;
    /* Take a SIMG: the bootrom does. Otherwise only a FIT is taken. */
    bool simg;
};

/*
 * Take the image over the UART and check it. When what arrives is no good, wait
 * for it to be sent again, for as long as it takes to get a good one. Only what
 * a resend cannot fix is returned: -ENOTSUP for an image this stage does not
 * take this way, -EINVAL for a SIMG that cannot go where it is meant to.
 *
 * On success *entry is where to start running, inside the SRAM of cfg.
 */
int boot_image_load_uart(const struct boot_image *image, const struct uart_boot *cfg,
                         uint32_t *entry);
