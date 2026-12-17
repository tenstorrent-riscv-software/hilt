/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * The memory an image from outside may be loaded to, as a list of windows.
 * Pure logic, so that the limits can be tested on the host.
 */

#ifndef __LOAD_WINDOW_H__
#define __LOAD_WINDOW_H__

#include <types.h>

struct load_window {
    uint32_t base;
    uint32_t size;
};

/*
 * May size bytes at addr be loaded? They have to lie entirely inside one of
 * the n windows, and cannot wrap the address space. A size of 0 is allowed at
 * an address in a window, including one past its end.
 */
bool load_windows_ok(const struct load_window *windows, size_t n, uint32_t addr,
                     size_t size);

#endif /* __LOAD_WINDOW_H__ */
