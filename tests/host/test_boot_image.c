/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Host-side unit tests for checking a SIMG that is already in memory, as one
 * received over the UART is. Takes a golden SIMG file produced by
 * tools/mksimg.py.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "image/boot_image.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            failures++;                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

#define SLOT_SIZE 0x10000

static uint8_t *slot;
static size_t simg_len;
static uint8_t golden[SLOT_SIZE];

static struct boot_image image(void)
{
    return (struct boot_image){
        .name = "test",
        .simg.type = SIMG_PAYLOAD_HILT_BOOT,
        .simg.domain = SIMG_DOMAIN_ZSBL,
        .simg.exec = true,
        .load_addr = (uintptr_t)slot,
        .max_size = SLOT_SIZE,
    };
}

/* Put a fresh copy of the golden SIMG in the slot, with junk after it. */
static void reload(void)
{
    memset(slot, 0xa5, SLOT_SIZE);
    memcpy(slot, golden, simg_len);
}

static int check(const struct boot_image *img, size_t len, uint32_t *entry)
{
    *entry = 0xdeadbeef;
    return boot_image_check_simg(img, len, entry);
}

static void test_valid(void)
{
    struct boot_image img = image();
    uint32_t entry;

    reload();
    CHECK(check(&img, simg_len, &entry) == 0);
    CHECK(entry == (uint32_t)(uintptr_t)slot);

    /* The sender may pad the file out to a whole block. */
    reload();
    CHECK(check(&img, simg_len + 100, &entry) == 0);
    CHECK(entry == (uint32_t)(uintptr_t)slot);

    /* An image that is not to be executed has no entry. */
    img.simg.exec = false;
    CHECK(check(&img, simg_len, &entry) == 0);
    CHECK(entry == 0);
}

static void test_short_and_long(void)
{
    struct boot_image img = image();
    uint32_t entry;

    reload();
    CHECK(check(&img, simg_len - 1, &entry) == -EBADMSG);
    CHECK(check(&img, SIMG_HEADER_SIZE, &entry) == -EBADMSG);
    CHECK(check(&img, SIMG_HEADER_SIZE - 1, &entry) == -EBADMSG);
    CHECK(check(&img, 0, &entry) == -EBADMSG);
    CHECK(check(&img, SLOT_SIZE + 1, &entry) == -EINVAL);
}

static void test_corrupt(void)
{
    struct boot_image img = image();
    uint32_t entry;

    /* A bit flipped in the payload. */
    reload();
    slot[SIMG_HEADER_SIZE + 10] ^= 1;
    CHECK(check(&img, simg_len, &entry) == -EBADMSG);

    /* A bit flipped in the header. */
    reload();
    slot[0x30] ^= 1;
    CHECK(check(&img, simg_len, &entry) == -EBADMSG);

    /* A payload larger than the slot, even though the header CRC is wrong. */
    reload();
    img.max_size = simg_len - 1;
    CHECK(check(&img, simg_len - 1, &entry) != 0);
}

static void test_expectations(void)
{
    struct boot_image img = image();
    uint32_t entry;

    reload();
    img.simg.type = SIMG_PAYLOAD_PLATFORM_FW;
    CHECK(check(&img, simg_len, &entry) == -EBADMSG);

    img = image();
    img.simg.domain = SIMG_DOMAIN_FSBL;
    CHECK(check(&img, simg_len, &entry) == -EBADMSG);

    img = image();
    img.is_fit = true;
    CHECK(check(&img, simg_len, &entry) == -EINVAL);

    img = image();
    img.max_size = SIMG_HEADER_SIZE;
    CHECK(check(&img, simg_len, &entry) == -EINVAL);

    CHECK(boot_image_check_simg(NULL, simg_len, &entry) == -EINVAL);
    img = image();
    CHECK(boot_image_check_simg(&img, simg_len, NULL) == -EINVAL);
}

int main(int argc, char **argv)
{
    FILE *f;

    if (argc != 2) {
        fprintf(stderr, "usage: %s golden.simg\n", argv[0]);
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (f == NULL) {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 2;
    }
    simg_len = fread(golden, 1, sizeof(golden), f);
    fclose(f);
    if (simg_len < SIMG_HEADER_SIZE + SIMG_SIGNATURE_SIZE || simg_len == sizeof(golden)) {
        fprintf(stderr, "bad golden image size %zu\n", simg_len);
        return 2;
    }

    slot = aligned_alloc(8, SLOT_SIZE);
    if (slot == NULL) {
        return 2;
    }

    test_valid();
    test_short_and_long();
    test_corrupt();
    test_expectations();

    free(slot);
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("all boot image tests passed");
    return 0;
}
