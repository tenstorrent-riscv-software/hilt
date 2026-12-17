/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Vendored from the standalone ymodem library, unchanged (commit 3403fd8).
 * Only the receiver is used by HILT. Excluded from clang-format like the other
 * code in lib/.
 */
/*
 * ymodem.h - standalone YMODEM (CRC-16, 128/1024-byte blocks, batch) library.
 *
 * Pure C99, no OS dependencies: all I/O goes through caller-supplied callbacks.
 */
#ifndef YMODEM_H
#define YMODEM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Return codes */
#define YMODEM_OK 0
/* Peer stopped responding, or never started. */
#define YMODEM_ERR_TIMEOUT (-1)
/* Remote sent CAN CAN. */
#define YMODEM_ERR_ABORTED (-2)
/* Transport read/write failure. */
#define YMODEM_ERR_IO (-3)
/* A file callback failed; the transfer was cancelled. */
#define YMODEM_ERR_CALLBACK (-4)
/* Unrecoverable protocol violation. */
#define YMODEM_ERR_PROTOCOL (-5)
/* Sender ended the file before the announced size. */
#define YMODEM_ERR_SHORT (-6)
/* Transfer refused by a receive policy flag. */
#define YMODEM_ERR_REFUSED (-7)

#define YMODEM_MAX_FILENAME 256

/* Byte transport (e.g. a tty). */
typedef struct {
	void *ctx;
	/* Read up to len bytes, waiting at most timeout_ms for the first byte.
	 * Return bytes read (>0), 0 on timeout, <0 on error. The receiver also
	 * reads with a timeout_ms of 0 after each ACK, to throw away what is
	 * already queued: that must return at once, with whatever is there. */
	int (*read)(void *ctx, uint8_t *buf, size_t len, unsigned timeout_ms);
	/* Write all len bytes. Return 0 on success, <0 on error. */
	int (*write)(void *ctx, const uint8_t *buf, size_t len);
} ymodem_io_t;

/*
 * Receive policy flags (ymodem_opts_t.flags). They only restrict what the
 * receiver will accept; a refused transfer is cancelled with CAN CAN and
 * ymodem_receive() returns YMODEM_ERR_REFUSED. Ignored by the sender.
 */

/* Refuse a file announced as 0 bytes. */
#define YMODEM_OPT_NO_EMPTY_FILES (1u << 0)
/* Refuse a second file in the batch: the first is delivered, then the next
 * header is cancelled. */
#define YMODEM_OPT_SINGLE_FILE (1u << 1)
/* An end of batch before any file is ACKed, and the receiver keeps asking for
 * a file: it is the sender of an earlier transfer, asking again for the ACK
 * that was lost. Without this an empty batch, as ymodem_send() sends when it
 * has no file, is a transfer that ends there, successfully. */
#define YMODEM_OPT_ACK_STALE_END (1u << 2)

/*
 * Tunables. Pass NULL to use defaults; zero fields also select defaults.
 *
 * timeout_ms     per-packet timeout (default 1000)
 * retries        per-packet retry limit (default 10)
 * start_retries  receiver: 'C' polls / sender: seconds-ish to wait for the
 *                peer to start (default 60)
 * flags          YMODEM_OPT_* receive policy (default 0)
 */
typedef struct {
	unsigned timeout_ms;
	unsigned retries;
	unsigned start_retries;
	unsigned flags;
} ymodem_opts_t;

/* ---- Receiving ---- */
typedef struct {
	void *ctx;
	/* A new file begins. size is -1 if the sender did not report it.
	 * Return 0 to accept, nonzero to cancel the transfer. */
	int (*open)(void *ctx, const char *name, long size);
	/* File data. Already trimmed to the announced size. 0 = ok. */
	int (*write)(void *ctx, const uint8_t *data, size_t len);
	/* File complete (or aborted when ok == 0). */
	void (*close)(void *ctx, int ok);
} ymodem_rx_t;

/* Receive a whole batch. Returns YMODEM_OK after the sender's end-of-batch. */
int ymodem_receive(const ymodem_io_t *io, const ymodem_rx_t *rx,
		   const ymodem_opts_t *opts);

/* ---- Sending ---- */
typedef struct {
	void *ctx;
	/* Advance to next file. Fill name (capacity cap) and *size.
	 * Return 1 if a file is available, 0 when the batch is done, <0 on
	 * error. */
	int (*next)(void *ctx, char *name, size_t cap, long *size);
	/* Read file data. Return bytes read, 0 at EOF, <0 on error. */
	long (*read)(void *ctx, uint8_t *buf, size_t len);
} ymodem_tx_t;

int ymodem_send(const ymodem_io_t *io, const ymodem_tx_t *tx,
		const ymodem_opts_t *opts);

/* CRC-16/XMODEM (poly 0x1021, init 0), exposed for testing. */
uint16_t ymodem_crc16(const uint8_t *data, size_t len);

const char *ymodem_strerror(int err);

#ifdef __cplusplus
}
#endif
#endif
