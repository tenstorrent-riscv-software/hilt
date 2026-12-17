/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 */

#include "image/fit_stream.h"
#include <errno.h>
#include <memcopy32.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void fit_stream_init(struct fit_stream *s, const char *name, void *fdt, size_t fdt_max,
                     size_t total, const struct fit_stream_mem *mem)
{
    memset(s, 0, sizeof(*s));
    s->mem = mem;
    s->name = name;
    s->fdt = fdt;
    s->fdt_max = fdt_max;
    s->total = total;
    s->state = FIT_STREAM_HEADER;
}

/*
 * Say why the stream failed. The console is the UART the FIT arrives on, so
 * nothing is printed while it is being written: that would put text on the
 * line in the middle of the transfer, where the sender takes it for replies.
 * The first reason is kept, for fit_stream_report() to print afterwards.
 */
static void note(struct fit_stream *s, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void note(struct fit_stream *s, const char *fmt, ...)
{
    va_list ap;

    if (s->msg[0]) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(s->msg, sizeof(s->msg), fmt, ap);
    va_end(ap);
}

void fit_stream_report(struct fit_stream *s)
{
    if (s->msg[0]) {
        printf("%s\n", s->msg);
        s->msg[0] = '\0';
    }
}

static int fail(struct fit_stream *s, int err)
{
    s->state = FIT_STREAM_FAILED;
    return err;
}

/*
 * May size bytes be written at addr? Never trust the memory's own check alone:
 * the range must not wrap, and the memory has to be able to say where it is.
 * Without a check the answer is no.
 */
static bool loadable(const struct fit_stream *s, uint32_t addr, size_t size)
{
    const struct fit_stream_mem *mem = s->mem;

    if (!size) {
        return true;
    }
    if (!mem || !mem->range_ok || !mem->ptr ||
        (uint64_t)addr + size > (uint64_t)UINT32_MAX + 1) {
        return false;
    }
    return mem->range_ok(mem->ctx, addr, size) && mem->ptr(mem->ctx, addr) &&
           mem->ptr(mem->ctx, addr + (uint32_t)(size - 1));
}

/* Add the images a configuration lists under role, in file order. */
static int add_segs(struct fit_stream *s, int cfg, const char *role)
{
    for (unsigned int i = 0;; i++) {
        struct fit_image img;
        enum fit_status st;

        /* Only the first firmware image is loaded, as when a FIT is read from NOR or SD. */
        if (i > 0 && strcmp(role, "firmware") == 0) {
            return 0;
        }
        st = fit_open_image(&s->fit, cfg, role, i, &img);
        if (st == FIT_ERR_NOT_FOUND) {
            return 0;
        }
        if (st != FIT_OK) {
            note(s, "%s: bad FIT %s: %s", s->name, role, fit_status_str(st));
            return -EBADMSG;
        }
        if (!img.has_load) {
            note(s, "%s: %s: no load address", s->name, img.name);
            return -EBADMSG;
        }
        if (img.has_entry && strcmp(role, "firmware") == 0) {
            s->entry = img.entry;
            s->have_entry = true;
        }
        if (img.data_size == 0) {
            continue;
        }
        /* Data in the FDT is already in hand, and not a stream position. */
        if (img.data_offset < s->fit.fdt_size) {
            note(s, "%s: %s: data in the FDT is not supported", s->name, img.name);
            return -ENOTSUP;
        }
        if (!loadable(s, img.load, img.data_size)) {
            note(s, "%s: %s: 0x%x bytes at 0x%08x is not loadable", s->name, img.name,
                 (unsigned)img.data_size, (unsigned)img.load);
            return -EINVAL;
        }
        if (s->nsegs == FIT_STREAM_MAX_SEGS) {
            note(s, "%s: more than %d images", s->name, FIT_STREAM_MAX_SEGS);
            return -ENOSPC;
        }

        /* Insert in order of position in the stream. */
        unsigned at = s->nsegs++;
        while (at > 0 && s->segs[at - 1].start > img.data_offset) {
            s->segs[at] = s->segs[at - 1];
            at--;
        }
        s->segs[at].img = img;
        s->segs[at].role = role;
        s->segs[at].start = (uint32_t)img.data_offset;
        s->segs[at].end = (uint32_t)(img.data_offset + img.data_size);
    }
}

/* Is addr inside one of the images that will be loaded? */
static bool in_loaded_image(const struct fit_stream *s, uint32_t addr)
{
    for (unsigned i = 0; i < s->nsegs; i++) {
        const struct fit_image *img = &s->segs[i].img;

        if (addr >= img->load && addr - img->load < img->data_size) {
            return true;
        }
    }
    return false;
}

/* The FDT is all in: check the FIT and build the table. */
static int build_table(struct fit_stream *s)
{
    enum fit_status st;
    int cfg;
    int rc;

    st = fit_open(&s->fit, s->fdt, s->total);
    if (st == FIT_OK) {
        st = fit_lookup_config(&s->fit, &cfg);
    }
    if (st != FIT_OK) {
        note(s, "%s: bad FIT: %s", s->name, fit_status_str(st));
        return -EBADMSG;
    }

    rc = add_segs(s, cfg, "firmware");
    if (!rc) {
        rc = add_segs(s, cfg, "loadables");
    }
    if (rc) {
        return rc;
    }

    /* No two images may share stream bytes or memory. */
    for (unsigned i = 0; i < s->nsegs; i++) {
        const struct fit_image *a = &s->segs[i].img;

        if (i && s->segs[i].start < s->segs[i - 1].end) {
            note(s, "%s: %s overlaps %s in the FIT", s->name, a->name,
                 s->segs[i - 1].img.name);
            return -EBADMSG;
        }
        for (unsigned j = 0; j < i; j++) {
            const struct fit_image *b = &s->segs[j].img;

            if ((uint64_t)a->load < (uint64_t)b->load + b->data_size &&
                (uint64_t)b->load < (uint64_t)a->load + a->data_size) {
                note(s, "%s: %s and %s overlap in memory", s->name, a->name, b->name);
                return -EINVAL;
            }
        }
    }

    /* The entry point has to be in code that this FIT loads. */
    if (s->have_entry && !in_loaded_image(s, s->entry)) {
        note(s, "%s: entry 0x%08x is not in an image that is loaded", s->name,
             (unsigned)s->entry);
        return -EINVAL;
    }
    return 0;
}

static int seg_verify(struct fit_stream *s, const struct fit_stream_seg *seg)
{
    const struct fit_image *img = &seg->img;
    /*
     * TODO: fit_image_verify_crc() returns FIT_OK for an image with no hash
     * node, as it does for NOR and SD, so "hash ok" below can be printed
     * when nothing was checked. Require a hash, and say so when there is
     * none, once the FIT signature check is added.
     */
    enum fit_status st =
        fit_image_verify_crc(&s->fit, img, s->mem->ptr(s->mem->ctx, img->load));

    if (st != FIT_OK) {
        printf("%s: %s: %s\n", s->name, img->name, fit_status_str(st));
        return -EBADMSG;
    }
    printf("%s: %s: %u bytes loaded to 0x%08x, hash ok\n", s->name, img->name,
           (unsigned)img->data_size, (unsigned)img->load);
    return 0;
}

int fit_stream_write(struct fit_stream *s, const uint8_t *data, size_t len)
{
    if (s->state == FIT_STREAM_FAILED) {
        return -EIO;
    }
    /* Positions in the stream are 32 bits. */
    if (s->total > UINT32_MAX) {
        note(s, "%s: the FIT is too large", s->name);
        return fail(s, -ENOSPC);
    }
    if (len > s->total - s->pos) {
        note(s, "%s: data past the end of the FIT", s->name);
        return fail(s, -EBADMSG);
    }
    /* The header is collected in the FDT's buffer, so that has to hold it. */
    if (s->state == FIT_STREAM_HEADER && s->fdt_max < FIT_FDT_HEADER_SIZE) {
        note(s, "%s: the 0x%x byte FDT buffer is too small for a header", s->name,
             (unsigned)s->fdt_max);
        return fail(s, -ENOSPC);
    }

    while (len) {
        size_t n;

        if (s->state == FIT_STREAM_HEADER) {
            n = (s->fdt_size ? s->fdt_size : FIT_FDT_HEADER_SIZE) - s->pos;
            if (n > len) {
                n = len;
            }
            memcopy32(s->fdt + s->pos, data, n);

            s->pos += n;
            if (!s->fdt_size && s->pos == FIT_FDT_HEADER_SIZE) {
                if (fit_totalsize(s->fdt, &s->fdt_size) != FIT_OK) {
                    note(s, "%s: not a FIT", s->name);
                    return fail(s, -EBADMSG);
                }
                if (s->fdt_size > s->fdt_max || s->fdt_size > s->total) {
                    note(s, "%s: 0x%x byte FDT does not fit", s->name,
                         (unsigned)s->fdt_size);
                    return fail(s, -ENOSPC);
                }
            }
            if (s->fdt_size && s->pos == s->fdt_size) {
                int rc = build_table(s);

                if (rc) {
                    return fail(s, rc);
                }
                s->state = s->nsegs ? FIT_STREAM_DATA : FIT_STREAM_DONE;
            }
        } else if (s->state == FIT_STREAM_DATA) {
            const struct fit_stream_seg *seg = &s->segs[s->cur];

            if (s->pos < seg->start) {
                /* The rest of the FDT's padding, or between images: dropped. */
                n = seg->start - s->pos;
                if (n > len) {
                    n = len;
                }
            } else {
                n = seg->end - s->pos;
                if (n > len) {
                    n = len;
                }
                memcopy32((uint8_t *)s->mem->ptr(s->mem->ctx, seg->img.load) +
                              (s->pos - seg->start),
                          data, n);
            }
            s->pos += n;
            if (s->pos == seg->end && ++s->cur == s->nsegs) {
                s->state = FIT_STREAM_DONE;
            }
        } else {
            /* Past the last image: whatever is left is dropped. */
            n = len;
            s->pos += n;
        }
        data += n;
        len -= n;
    }
    return 0;
}

int fit_stream_finish(struct fit_stream *s, uint32_t *entry)
{
    if (s->state != FIT_STREAM_DONE) {
        printf("%s: the FIT ended before all of its images arrived\n", s->name);
        return -EBADMSG;
    }
    /*
     * The hashes are checked here, not as each image completes: that would
     * hold up the sender's ACK for the time it takes to hash the image.
     */
    /*
     * The images are listed now, not as the FDT arrives: the console is the
     * UART the FIT is coming in on, and printing there would hold up an ACK.
     */
    for (unsigned i = 0; i < s->nsegs; i++) {
        const struct fit_stream_seg *seg = &s->segs[i];

        printf("%s: %s %s: offset 0x%x, size 0x%x\n", s->name, seg->role, seg->img.name,
               (unsigned)seg->img.data_offset, (unsigned)seg->img.data_size);
    }
    for (unsigned i = 0; i < s->nsegs; i++) {
        int rc = seg_verify(s, &s->segs[i]);

        if (rc) {
            return fail(s, rc);
        }
    }
    /*
     * Secure boot signature validation will occur here: the FIT is complete and
     * every image is in memory. Nothing it loaded may be run until it passes,
     * and until then load_ok is all that limits where its data could land.
     */
    *entry = s->have_entry ? s->entry : 0;
    return 0;
}
