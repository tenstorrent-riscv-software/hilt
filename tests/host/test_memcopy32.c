/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Host-side unit test of memcopy32: the right bytes for every alignment and
 * length, and nothing written outside the destination.
 */

#include <memcopy32.h>
#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

#define GUARD  8
#define MAXLEN 40

int main(void)
{
    _Alignas(8) static uint8_t src[MAXLEN + 8];
    _Alignas(8) static uint8_t dst[GUARD + 8 + MAXLEN + GUARD];
    _Alignas(8) static uint8_t want[sizeof(dst)];

    for (size_t i = 0; i < sizeof(src); i++) {
        src[i] = (uint8_t)(i * 7 + 1);
    }

    for (size_t soff = 0; soff < 4; soff++) {
        for (size_t doff = 0; doff < 4; doff++) {
            for (size_t len = 0; len <= MAXLEN; len++) {
                uint8_t *d = dst + GUARD + doff;
                void *rc;

                memset(dst, 0xa5, sizeof(dst));
                memset(want, 0xa5, sizeof(want));
                memcpy(want + GUARD + doff, src + soff, len);

                rc = memcopy32(d, src + soff, len);
                CHECK(rc == d);
                CHECK(memcmp(dst, want, sizeof(dst)) == 0);
            }
        }
    }

    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    printf("memcopy32: ok\n");
    return 0;
}
