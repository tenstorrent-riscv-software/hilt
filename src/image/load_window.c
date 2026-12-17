/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 */

#include "image/load_window.h"

#define ADDRESS_SPACE (1ULL << 32)

bool load_windows_ok(const struct load_window *windows, size_t n, uint32_t addr,
                     size_t size)
{
    if ((uint64_t)addr + size > ADDRESS_SPACE) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const struct load_window *w = &windows[i];

        /* A window cannot go past the end of the address space either. */
        if ((uint64_t)w->base + w->size > ADDRESS_SPACE) {
            continue;
        }
        if (addr >= w->base && size <= w->size && addr - w->base <= w->size - size) {
            return true;
        }
    }
    return false;
}
