/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2025-2026 Tenstorrent USA, Inc.
 *
 * Receive a FIT as a byte stream, such as over the UART, and write each of its
 * images to its load address as the data arrives.
 *
 * The FDT comes first. Once all of it is in, every image is checked and a table
 * of where each image sits in the stream and where it goes in memory is built,
 * and nothing is written before that passes. That includes that the entry point
 * of the firmware is inside one of the images. The table is kept in file order,
 * as the stream is sequential. A chunk is routed by its position in the stream:
 * bytes of an image go to its load address and anything else, such as the
 * padding between images, is dropped. The images are verified against their
 * hashes when the stream is finished, so that no write has to wait for a hash.
 * Until then what has been written is not known to be good.
 *
 * Pure logic, no hardware access, so it compiles into both the firmware and the
 * host unit tests. Images must use external data (`data-offset`/`data-size`).
 */

#pragma once

#include "image/fit.h"
#include <types.h>

#ifdef ENABLE_FDT

#define FIT_STREAM_MAX_SEGS 8

/* How the stream reaches memory. */
struct fit_stream_mem {
    void *ctx;
    /* May [addr, addr + size) be written? */
    bool (*range_ok)(void *ctx, uint32_t addr, size_t size);
    /* Where target address addr is for this code: the same on the target. */
    void *(*ptr)(void *ctx, uint32_t addr);
};

struct fit_stream_seg {
    struct fit_image img;
    const char *role; /* "firmware" or "loadables", for the listing */
    uint32_t start;   /* position in the stream of the first byte */
    uint32_t end;     /* and one past the last */
};

enum fit_stream_state {
    FIT_STREAM_HEADER, /* collecting the FDT */
    FIT_STREAM_DATA,   /* routing image data */
    FIT_STREAM_DONE,   /* every image is in, to be verified at finish */
    FIT_STREAM_FAILED,
};

struct fit_stream {
    const struct fit_stream_mem *mem;
    const char *name; /* for messages */
    uint8_t *fdt;     /* room for the FDT */
    size_t fdt_max;
    size_t total; /* size of the whole FIT, as announced by the sender */
    size_t pos;   /* bytes received so far */
    size_t fdt_size;
    struct fit fit;
    struct fit_stream_seg segs[FIT_STREAM_MAX_SEGS];
    unsigned nsegs;
    unsigned cur; /* the first segment that is not complete */
    uint32_t entry;
    bool have_entry;
    enum fit_stream_state state;
    char msg[112]; /* why the stream failed, until it is reported */
};

/*
 * fdt/fdt_max is where the FDT is kept, and it must stay valid until the end.
 * total is the size of the whole FIT.
 */
void fit_stream_init(struct fit_stream *s, const char *name, void *fdt, size_t fdt_max,
                     size_t total, const struct fit_stream_mem *mem);

/* Feed the next len bytes of the stream. Returns 0, or -errno, after which the
 * stream must not be fed again. */
int fit_stream_write(struct fit_stream *s, const uint8_t *data, size_t len);

/*
 * Print why the stream failed, if it did, and only once. fit_stream_write()
 * prints nothing itself, as the console may be the line the FIT is arriving
 * on, so this is for the caller to call after the transfer.
 */
void fit_stream_report(struct fit_stream *s);

/* The stream has ended: verify the images. 0 if every image arrived and
 * verified, with the firmware's entry point (0 if it has none), or -errno. */
int fit_stream_finish(struct fit_stream *s, uint32_t *entry);

#endif /* ENABLE_FDT */
