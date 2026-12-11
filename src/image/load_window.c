/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 */

#include "image/load_window.h"

bool load_windows_ok(const struct load_window *windows, size_t n, uint32_t addr,
                     size_t size)
{
    for (size_t i = 0; i < n; i++) {
        const struct load_window *w = &windows[i];

        if (addr >= w->base && size <= w->size && addr - w->base <= w->size - size) {
            return true;
        }
    }
    return false;
}
