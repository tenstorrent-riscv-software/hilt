/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 */

#include <memcopy32.h>
#include <string.h>

typedef uint32_t __attribute__((may_alias)) u32_alias;

void *memcopy32(void *dst, const void *src, size_t len)
{
    uint8_t *d = dst;
    const uint8_t *s = src;

    if (((uintptr_t)d | (uintptr_t)s) & 3) {
        return memcpy(dst, src, len);
    }

    /*
     * The stores are volatile, or the compiler turns the loop back into a
     * call to memcpy, which stores bytes.
     */
    for (; len >= 4; len -= 4, d += 4, s += 4) {
        *(volatile u32_alias *)d = *(const u32_alias *)s;
    }

    /* The 1 to 3 bytes after the last whole word. */
    while (len--) {
        *d++ = *s++;
    }
    return dst;
}
