/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 */

#ifndef __MEMCOPY32_H__
#define __MEMCOPY32_H__

#include <types.h>

/*
 * Copy len bytes to dst with 32-bit stores, for memory that has to be written a
 * word at a time. The memcpy of a size optimised libc is a byte loop.
 *
 * Both dst and src have to be word aligned to get that. If either is not, this
 * is a plain memcpy. When they are aligned, whole words are copied with 32-bit
 * loads and stores, and only the 1 to 3 bytes after the last whole word are
 * stored singly, so a len that is a multiple of 4 is only ever written with
 * 32-bit stores.
 *
 * The regions must not overlap. Returns dst.
 */
void *memcopy32(void *dst, const void *src, size_t len);

#endif /* __MEMCOPY32_H__ */
