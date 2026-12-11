/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 */

#include "image/boot_image.h"
#include "image/fit.h"
#include "image/simg.h"
#include <errno.h>
#include <stdio.h>
#include <types.h>

/* Check the header of a SIMG against what the image expects of it. */
static int check_simg_header(const struct boot_image *image,
                             const struct simg_header *hdr)
{
    enum simg_status st;

    st = simg_validate_header(hdr);
    if (st == SIMG_OK) {
        st = simg_check_domain(hdr, image->simg.domain);
    }
    if (st == SIMG_OK && hdr->payload_type != image->simg.type) {
        st = SIMG_ERR_PAYLOAD_TYPE;
    }
    if (st != SIMG_OK) {
        printf("%s: bad SIMG header: %s\n", image->name, simg_status_str(st));
        return -EBADMSG;
    }

    if (hdr->payload_length > image->max_size - SIMG_HEADER_SIZE - SIMG_SIGNATURE_SIZE) {
        printf("%s: %u byte payload does not fit the 0x%x byte slot\n", image->name,
               (unsigned)hdr->payload_length, (unsigned)image->max_size);
        return -ENOSPC;
    }
    return 0;
}

/* Check the payload of a SIMG in memory at load_addr and set the entry. */
static int check_simg_payload(const struct boot_image *image, uint32_t *entry)
{
    const uint8_t *dest = (const uint8_t *)image->load_addr;
    const struct simg_header *hdr = (const struct simg_header *)dest;
    enum simg_status st;

    st = simg_verify_payload_crc(hdr, dest + SIMG_HEADER_SIZE,
                                 (size_t)hdr->payload_length);
    if (st != SIMG_OK) {
        printf("%s: %s\n", image->name, simg_status_str(st));
        return -EBADMSG;
    }

    /*
     * The entry for a simg is always the load adresses. The first byte of the
     * header contains a jump to +512 bytes. 0 is an invalid entry for HILT.
     */
    *entry = 0;
    if (image->simg.exec) {
        *entry = image->load_addr;
    }
    printf("%s: %u bytes loaded to 0x%08x, CRC ok\n", image->name,
           (unsigned)hdr->payload_length, (unsigned)image->load_addr);
    return 0;
}

int load_simg(const struct boot_image *image, boot_image_read_fn read, void *ctx,
              uint32_t *entry)
{
    uint8_t *dest = (uint8_t *)image->load_addr;
    struct simg_header *hdr = (struct simg_header *)dest;
    int rc;

    if (image->max_size < SIMG_HEADER_SIZE + SIMG_SIGNATURE_SIZE) {
        return -EINVAL;
    }

    rc = read(ctx, 0, hdr, SIMG_HEADER_SIZE);
    if (rc) {
        printf("%s: header read failed: %d\n", image->name, rc);
        return rc;
    }

    rc = check_simg_header(image, hdr);
    if (rc) {
        return rc;
    }

    rc = read(ctx, SIMG_HEADER_SIZE, dest + SIMG_HEADER_SIZE,
              (size_t)(hdr->payload_length + SIMG_SIGNATURE_SIZE));
    if (rc) {
        printf("%s: payload read failed: %d\n", image->name, rc);
        return rc;
    }

    return check_simg_payload(image, entry);
}

int boot_image_check_simg(const struct boot_image *image, size_t len, uint32_t *entry)
{
    const struct simg_header *hdr;
    int rc;

    if (!image || !entry || image->is_fit) {
        return -EINVAL;
    }
    if (image->max_size < SIMG_HEADER_SIZE + SIMG_SIGNATURE_SIZE ||
        len > image->max_size) {
        return -EINVAL;
    }
    if (len < SIMG_HEADER_SIZE) {
        printf("%s: %u bytes is too short for a SIMG header\n", image->name,
               (unsigned)len);
        return -EBADMSG;
    }

    hdr = (const struct simg_header *)image->load_addr;
    rc = check_simg_header(image, hdr);
    if (rc) {
        return rc;
    }

    /* The sender may pad the file out to a whole block. */
    if (len < SIMG_HEADER_SIZE + hdr->payload_length + SIMG_SIGNATURE_SIZE) {
        printf("%s: %u bytes is too short for the %u byte payload\n", image->name,
               (unsigned)len, (unsigned)hdr->payload_length);
        return -EBADMSG;
    }

    return check_simg_payload(image, entry);
}

static int fit_errno(enum fit_status st)
{
    return st == FIT_ERR_TOO_LARGE ? -ENOSPC : -EBADMSG;
}

/* Read one FIT image from the boot medium to its load address and check it. */
static int load_fit_image(const struct boot_image *image, const char *prop, int cfg,
                          boot_image_read_fn read, int idx, void *ctx,
                          const struct fit *fit, struct fit_image *img)
{
    enum fit_status st;
    void *dest;
    int rc;

    st = fit_open_image(fit, cfg, prop, idx, img);
    if (st == FIT_ERR_NOT_FOUND) {
        return -ENOENT;
    }
    if (st != FIT_OK) {
        printf("%s: bad FIT %s: %s\n", image->name, prop, fit_status_str(st));
        return fit_errno(st);
    }

    if (!img->has_load) {
        printf("%s: %s: no load address\n", image->name, img->name);
        return -EBADMSG;
    }

    if (image->load_ok && !image->load_ok(img->load, img->data_size)) {
        printf("%s: %s: 0x%x bytes at 0x%08x is not loadable\n", image->name, img->name,
               (unsigned)img->data_size, (unsigned)img->load);
        return -EINVAL;
    }

    /* fit_open() bounded data_offset + data_size by max_size, so no overflow. */
    dest = (void *)(uintptr_t)img->load;
    rc = read(ctx, (uint32_t)img->data_offset, dest, img->data_size);
    if (rc) {
        printf("%s: %s: read failed: %d\n", image->name, img->name, rc);
        return rc;
    }

    st = fit_image_verify_crc(fit, img, dest);
    if (st != FIT_OK) {
        printf("%s: %s: %s\n", image->name, img->name, fit_status_str(st));
        return fit_errno(st);
    }

    printf("%s: %s: %u bytes loaded to 0x%08x, hash ok\n", image->name, img->name,
           (unsigned)img->data_size, (unsigned)img->load);
    return 0;
}

/*
 * Is the firmware's entry point inside an image that is to be loaded? The images
 * loaded are the first firmware image, as in load_fit(), and the loadables. A FIT
 * that cannot be read is left for the load to report.
 */
static bool fit_entry_loaded(const struct fit *fit, int cfg, uint32_t entry)
{
    static const char *const roles[] = { "firmware", "loadables" };
    struct fit_image img;

    for (size_t r = 0; r < sizeof(roles) / sizeof(roles[0]); r++) {
        for (unsigned int i = 0; fit_open_image(fit, cfg, roles[r], i, &img) == FIT_OK;
             i++) {
            if (r == 0 && i > 0) {
                break; /* only the first firmware image is loaded */
            }
            if (img.has_load && entry >= img.load && entry - img.load < img.data_size) {
                return true;
            }
        }
    }
    return false;
}

/* Load the entire fit images from boot media into memory */
static int load_fit(const struct boot_image *image, boot_image_read_fn read, void *ctx,
                    uint32_t *entry)
{
    const size_t hdr_size = FIT_FDT_HEADER_SIZE;
    uint8_t *fdt = (uint8_t *)image->load_addr;
    size_t fdt_size;
    struct fit_image img;
    enum fit_status st;
    struct fit fit;
    int cfg;
    int rc;

    /* The slot and the fdt buffer must be able to hold the fdt */
    if (image->max_size < hdr_size || image->fdt_max_size < hdr_size) {
        return -EINVAL;
    }

    /* The FDT header says how large the FDT is. */
    rc = read(ctx, 0, fdt, hdr_size);
    if (rc) {
        printf("%s: header read failed: %d\n", image->name, rc);
        return rc;
    }
    if (fit_totalsize(fdt, &fdt_size) != FIT_OK) {
        printf("%s: not a FIT\n", image->name);
        return -EBADMSG;
    }
    if (fdt_size > image->max_size) {
        printf("%s: 0x%x byte FDT does not fit the 0x%x byte slot\n", image->name,
               (unsigned)fdt_size, (unsigned)image->max_size);
        return -ENOSPC;
    }
    if (fdt_size > image->fdt_max_size) {
        printf("%s: 0x%x byte FDT does not fit the 0x%x byte FDT buffer\n", image->name,
               (unsigned)fdt_size, (unsigned)image->fdt_max_size);
        return -ENOSPC;
    }

    rc = read(ctx, hdr_size, fdt + hdr_size, fdt_size - hdr_size);
    if (rc) {
        printf("%s: FDT read failed: %d\n", image->name, rc);
        return rc;
    }

    st = fit_open(&fit, fdt, image->max_size);
    if (st == FIT_OK) {
        st = fit_lookup_config(&fit, &cfg);
    }
    if (st != FIT_OK) {
        printf("%s: bad FIT: %s\n", image->name, fit_status_str(st));
        return fit_errno(st);
    }

    /* 0 is an invalid entry for HILT: nothing to hand off to. */
    *entry = 0;

    /* Nothing is loaded for an entry point that is not in the code loaded. */
    st = fit_open_image(&fit, cfg, "firmware", 0, &img);
    if (st == FIT_OK && img.has_entry && !fit_entry_loaded(&fit, cfg, img.entry)) {
        printf("%s: entry 0x%08x is not in an image that is loaded\n", image->name,
               (unsigned)img.entry);
        return -EINVAL;
    }

    /* First load firmware, there should only be at most 1 */
    rc = load_fit_image(image, "firmware", cfg, read, 0, ctx, &fit, &img);
    if (rc && rc != -ENOENT) {
        return rc;
    }
    if (!rc && img.has_entry) {
        *entry = img.entry;
    }

    /* Now load all loadables */
    for (int i = 0;; i++) {
        rc = load_fit_image(image, "loadables", cfg, read, i, ctx, &fit, &img);
        if (rc == -ENOENT) { /* End of the list of images */
            break;
        }
        if (rc) {
            return rc;
        }
    }
    return 0;
}

int boot_image_load_image(const struct boot_image *image, boot_image_read_fn read,
                          void *ctx, uint32_t *entry)
{
    if (!image || !ctx || !entry) {
        return -EINVAL;
    }

    if (image->is_fit) {
        if (!fit_enabled()) {
            printf("%s: FIT images are not supported by this build\n", image->name);
            return -ENOTSUP;
        }
        return load_fit(image, read, ctx, entry);
    }
    return load_simg(image, read, ctx, entry);
}
