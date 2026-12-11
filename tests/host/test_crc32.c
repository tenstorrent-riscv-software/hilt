/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Host-side unit test of crc32, against the standard check value and a bit at a
 * time reference.
 */

#include <crc32.h>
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

static uint32_t reference(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xffffffffu;

    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return crc ^ 0xffffffffu;
}

int main(void)
{
    static uint8_t buf[4099];
    uint32_t x = 12345;

    /* The CRC-32 check value */
    CHECK(crc32_calc((const uint8_t *)"123456789", 9) == 0xcbf43926u);
    CHECK(crc32_calc((const uint8_t *)"", 0) == 0);

    for (size_t i = 0; i < sizeof(buf); i++) {
        x = x * 1103515245u + 12345u;
        buf[i] = (uint8_t)(x >> 16);
    }
    for (size_t len = 0; len < 300; len++) {
        CHECK(crc32_calc(buf, len) == reference(buf, len));
    }
    CHECK(crc32_calc(buf, sizeof(buf)) == reference(buf, sizeof(buf)));

    /* Pieces of any size give the same CRC */
    for (size_t cut = 0; cut <= 70; cut++) {
        uint32_t crc = crc32_update(0xffffffffu, buf, cut);

        crc = crc32_update(crc, buf + cut, 70 - cut);
        CHECK((crc ^ 0xffffffffu) == reference(buf, 70));
    }

    if (failures) {
        fprintf(stderr, "%d failures\n", failures);
        return 1;
    }
    printf("crc32: ok\n");
    return 0;
}
