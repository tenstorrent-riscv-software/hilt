/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 Tenstorrent USA, Inc.
 *
 * Vendored from the standalone ymodem library (commit 3403fd8). Only the
 * receiver is used by HILT. Excluded from clang-format like the other code in
 * lib/.
 *
 * Changed from upstream by HILT:
 *  - ymodem_receive()'s packet buffer is word aligned.
 *  - parse_header() reads the announced size within the block, not with
 *    strtol(), which needs a terminator that the sender may leave out.
 *  - ack() drops what is queued before it sends the ACK, not after.
 *  - Once a file is received, the wait for the next header, or for the end of
 *    the batch, is bounded by the retries of a packet, not by start_retries.
 *    So is the wait for the first data packet after a header is accepted.
 *    start_retries is only for the wait for the first header.
 */
#include "ymodem.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SOH 0x01
#define STX 0x02
#define EOT 0x04
#define ACK 0x06
#define NAK 0x15
#define CAN 0x18
#define CRC_REQ 'C'
#define PAD 0x1A /* CP/M EOF; fills the unused tail of the last block */

/*
 * Packet layout on the wire:
 *
 *   +-------+-----+------+--------------------+--------+--------+
 *   | SOH   | seq | ~seq | data               | CRC hi | CRC lo |
 *   | or    |     |      | 128 or 1024 bytes  |        |        |
 *   | STX   |     |      |                    |        |        |
 *   +-------+-----+------+--------------------+--------+--------+
 *    1 byte   1      1        PKT_SMALL/LARGE      1        1
 *
 * SOH announces a 128-byte data field and STX a 1024-byte one. ~seq is the
 * bitwise complement of seq, so seq ^ ~seq is always 0xFF; it guards against
 * a damaged sequence number. The CRC (CRC-16/XMODEM) covers the data only.
 */
#define PKT_SMALL 128  /* data bytes in an SOH packet */
#define PKT_LARGE 1024 /* data bytes in an STX packet */
#define PKT_SEQ_LEN 2  /* seq and ~seq: the header after the start byte */
#define PKT_HDR_LEN (1 + PKT_SEQ_LEN) /* start byte, seq, ~seq */
#define PKT_CRC_LEN 2		      /* CRC-16, sent high byte first */

/* CRC-16/XMODEM: polynomial x^16 + x^12 + x^5 + 1, initial value 0. */
#define CRC16_POLY 0x1021
#define CRC16_TOP_BIT 0x8000

/* How long the line must stay silent after an EOT byte before we believe it. */
#define EOT_QUIET_MS 200

/* purge(): drain in 64-byte chunks, waiting up to 100 ms for each, and stop
 * after two silent reads in a row (or 1000 reads, so a sender that never stops
 * cannot trap us there). */
#define PURGE_CHUNK 64
#define PURGE_READ_MS 100
#define PURGE_QUIET_READS 2
#define PURGE_MAX_READS 1000

/* flush_in(): non-blocking look at what has already arrived, at most 64 reads
 * of 32 bytes. */
#define FLUSH_CHUNK 32
#define FLUSH_MAX_READS 64

/* wait_ack(): stray bytes (extra 'C's) to skip before giving up. */
#define ACK_SKIP_MAX 16

#define DEF_TIMEOUT 1000
#define DEF_RETRIES 10
#define DEF_START 60

typedef struct {
	const ymodem_io_t *io;
	unsigned timeout, retries, start, flags;
} sess_t;

static void sess_init(sess_t *s, const ymodem_io_t *io, const ymodem_opts_t *o)
{
	s->io = io;
	s->timeout = (o && o->timeout_ms) ? o->timeout_ms : DEF_TIMEOUT;
	s->retries = (o && o->retries) ? o->retries : DEF_RETRIES;
	s->start = (o && o->start_retries) ? o->start_retries : DEF_START;
	s->flags = o ? o->flags : 0;
}

uint16_t ymodem_crc16(const uint8_t *p, size_t n)
{
	uint16_t crc = 0;
	while (n--) {
		crc ^= (uint16_t)(*p++)
		       << 8; /* fold in the next byte, high end first */
		for (int i = 0; i < 8; i++) /* one shift per bit of the byte */
			crc = (crc & CRC16_TOP_BIT)
				      ? (uint16_t)((crc << 1) ^ CRC16_POLY)
				      : (uint16_t)(crc << 1);
	}
	return crc;
}

const char *ymodem_strerror(int e)
{
	switch (e) {
	case YMODEM_OK:
		return "ok";
	case YMODEM_ERR_TIMEOUT:
		return "timeout";
	case YMODEM_ERR_ABORTED:
		return "aborted by remote";
	case YMODEM_ERR_IO:
		return "transport I/O error";
	case YMODEM_ERR_CALLBACK:
		return "file callback failed";
	case YMODEM_ERR_PROTOCOL:
		return "protocol error";
	case YMODEM_ERR_SHORT:
		return "file ended before announced size";
	case YMODEM_ERR_REFUSED:
		return "transfer refused by receive policy";
	default:
		return "unknown error";
	}
}

/* ---- low level ---- */

static int put1(sess_t *s, uint8_t c)
{
	return s->io->write(s->io->ctx, &c, 1) < 0 ? YMODEM_ERR_IO : 0;
}

static void cancel(sess_t *s)
{
	static const uint8_t can[] = {CAN, CAN, CAN, CAN, CAN};
	s->io->write(s->io->ctx, can, sizeof can);
}

/* Read exactly n bytes, each wait bounded by timeout. */
static int read_exact(sess_t *s, uint8_t *buf, size_t n)
{
	while (n) {
		int r = s->io->read(s->io->ctx, buf, n, s->timeout);
		if (r < 0)
			return YMODEM_ERR_IO;
		if (r == 0)
			return YMODEM_ERR_TIMEOUT;
		buf += r;
		n -= (size_t)r;
	}
	return 0;
}

/* Discard what is already waiting, without waiting for more. */
static void drain(sess_t *s)
{
	uint8_t b[PURGE_CHUNK];
	int guard = PURGE_MAX_READS;

	while (guard-- && s->io->read(s->io->ctx, b, sizeof b, 0) > 0)
		;
}

/* ACK a packet. A sender that sends one packet at a time cannot have sent the
 * next yet, so anything already queued is a duplicate of the packet being
 * ACKed. Answering it would put a second ACK on the line, which the sender
 * takes for the ACK of the next packet, so it runs a packet ahead and the two
 * ends fall out of step. lrzsz's rz throws it away for the same reason.
 *
 * It is thrown away before the ACK is sent. Once the ACK is out the sender may
 * answer it at once, and what is then queued is the next packet, or the end of
 * the batch, which must not be dropped. */
static int ack(sess_t *s)
{
	drain(s);
	return put1(s, ACK);
}

/* Discard line noise until the line is quiet. */
static void purge(sess_t *s)
{
	uint8_t b[PURGE_CHUNK];
	int quiet = 0, guard = PURGE_MAX_READS;
	/* One silent read is not proof the sender is done: it may just have
	 * paused mid-packet (slow USB-serial, host scheduling). Ending the
	 * drain there leaves the rest of that packet in flight, and our NAK
	 * then lands ahead of it. Ask for two in a row. */
	while (guard-- && quiet < PURGE_QUIET_READS) {
		int r = s->io->read(s->io->ctx, b, sizeof b, PURGE_READ_MS);
		if (r < 0)
			return;
		quiet = r > 0 ? 0 : quiet + 1;
	}
}

/* PK_TIMEOUT: nothing arrived. PK_PARTIAL: a packet started but stalled, so
 * its tail may still be in flight and must be drained before we NAK. */
/* Tell the peer we are giving up, then swallow whatever it still has in
 * flight so the line is clean for the next attempt. */
static void abort_xfer(sess_t *s)
{
	cancel(s);
	purge(s);
}

enum { PK_OK, PK_EOT, PK_CAN, PK_TIMEOUT, PK_PARTIAL, PK_BAD, PK_IOERR };

/* Receive one packet. buf must hold 1024 bytes. */
static int rx_packet(sess_t *s, uint8_t *buf, size_t *len, uint8_t *seq,
		     unsigned first_timeout)
{
	/* Everything after the start byte, which is read separately below. */
	uint8_t c, tmp[PKT_SEQ_LEN + PKT_LARGE + PKT_CRC_LEN];
	size_t n;
	int r = s->io->read(s->io->ctx, &c, 1, first_timeout);
	if (r < 0)
		return PK_IOERR;
	if (r == 0)
		return PK_TIMEOUT;

	switch (c) {
	case SOH:
		n = PKT_SMALL;
		break;
	case STX:
		n = PKT_LARGE;
		break;
	case EOT: {
		/* EOT is one byte with no CRC or complement, so a stray 0x04 (a
		 * damaged header, or resync landing mid-packet) looks just like
		 * the end of the file. A sender that has really finished goes
		 * quiet and waits for our answer; anything still arriving means
		 * this was garbage. */
		unsigned quiet =
			s->timeout < EOT_QUIET_MS ? s->timeout : EOT_QUIET_MS;
		r = s->io->read(s->io->ctx, &c, 1, quiet);
		if (r < 0)
			return PK_IOERR;
		return r == 0 ? PK_EOT : PK_BAD;
	}
	case CAN:
		r = s->io->read(s->io->ctx, &c, 1, s->timeout);
		return (r == 1 && c == CAN) ? PK_CAN : PK_BAD;
	default:
		return PK_BAD;
	}

	/*
	 * The start byte is already in hand, so what is left of the packet is:
	 * the 2 header bytes (seq, ~seq), then n data bytes, then the 2 CRC
	 * bytes. That is where the "2 + n + 2" comes from, and why the CRC sits
	 * at tmp[2 + n] and the data starts at tmp + 2.
	 */
	r = read_exact(s, tmp, PKT_SEQ_LEN + n + PKT_CRC_LEN);
	if (r == YMODEM_ERR_IO)
		return PK_IOERR;
	if (r)
		return PK_PARTIAL;
	/* tmp[0] = seq, tmp[1] = ~seq: they must be exact complements. */
	if ((uint8_t)(tmp[0] ^ tmp[1]) != 0xFF)
		return PK_BAD;
	/* The CRC follows the data, high byte first. */
	uint16_t crc = (uint16_t)(tmp[PKT_SEQ_LEN + n] << 8 |
				  tmp[PKT_SEQ_LEN + n + 1]);
	if (crc != ymodem_crc16(tmp + PKT_SEQ_LEN, n))
		return PK_BAD;
	*seq = tmp[0];
	*len = n;
	memcpy(buf, tmp + PKT_SEQ_LEN, n);
	return PK_OK;
}

static int tx_packet(sess_t *s, uint8_t seq, const uint8_t *data, size_t n)
{
	uint8_t pkt[PKT_HDR_LEN + PKT_LARGE + PKT_CRC_LEN];
	pkt[0] = (n == PKT_LARGE) ? STX : SOH;
	pkt[1] = seq;
	pkt[2] = (uint8_t)~seq;
	memcpy(pkt + PKT_HDR_LEN, data, n); /* data follows the 3-byte header */
	uint16_t crc = ymodem_crc16(data, n);
	pkt[PKT_HDR_LEN + n] = (uint8_t)(crc >> 8); /* CRC high byte first */
	pkt[4 + n] = (uint8_t)crc;
	return s->io->write(s->io->ctx, pkt, PKT_HDR_LEN + n + PKT_CRC_LEN) < 0
		       ? YMODEM_ERR_IO
		       : 0;
}

/* ---- receiver ---- */

/* Parse block 0 payload: "name\0size[ mtime mode ...]\0" */
static int parse_header(const uint8_t *b, size_t n, char *name, size_t cap,
			long *size)
{
	const uint8_t *nul = memchr(b, 0, n);
	size_t len = nul ? (size_t)(nul - b) : n;
	if (len == n || len == 0 || len >= cap)
		return -1;
	memcpy(name, b, len + 1);
	*size = -1;
	/* The size is decimal digits, possibly followed by more fields. Stop
	 * at the first other byte or at the end of the block: nothing says the
	 * sender ended the digits with a NUL. A size too big for a long is
	 * clamped, which the receive policy refuses for being too large. */
	if (len + 1 < n && b[len + 1] >= '0' && b[len + 1] <= '9') {
		long v = 0;
		for (size_t i = len + 1; i < n && b[i] >= '0' && b[i] <= '9';
		     i++) {
			int d = b[i] - '0';
			if (v > (LONG_MAX - d) / 10) {
				v = LONG_MAX;
				break;
			}
			v = v * 10 + d;
		}
		*size = v;
	}
	return 0;
}

/* Strip directories so a sender cannot write outside the target. */
static void sanitize(char *name)
{
	char *p = name;
	for (char *q = name; *q; q++)
		if (*q == '/' || *q == '\\')
			p = q + 1;
	if (p != name)
		memmove(name, p, strlen(p) + 1);
}

int ymodem_receive(const ymodem_io_t *io, const ymodem_rx_t *rx,
		   const ymodem_opts_t *opts)
{
	sess_t s;
	uint8_t buf[PKT_LARGE] __attribute__((aligned(4)));
	size_t len;
	uint8_t seq;
	int ret;
	unsigned nfiles = 0;
	sess_init(&s, io, opts);

	for (;;) { /* one iteration per file; final iteration is end-of-batch */
		char name[YMODEM_MAX_FILENAME];
		long size;
		/* Waiting for the sender to start may be as long as the caller
		 * says. Once a file is in, what is awaited is the next header
		 * or the end of the batch, from a sender that has just been
		 * heard from, so it is only given the retries of a packet. A
		 * sender that is gone then fails the transfer, instead of
		 * leaving the caller here for the whole start budget. */
		unsigned tries = 0, max = nfiles ? s.retries : s.start;

		/* Block 0 */
		for (;;) {
			if (put1(&s, CRC_REQ))
				return YMODEM_ERR_IO;
			int r = rx_packet(&s, buf, &len, &seq, s.timeout);
			if (r == PK_OK && seq == 0) {
				/* An end-of-batch header before any file is not
				 * a real session: it is the sender of an
				 * earlier transfer, whose last ACK was lost,
				 * asking again. ACK it so that it can finish,
				 * and keep asking for a file rather than
				 * ending this transfer with nothing received. */
				if (buf[0] == 0 && nfiles == 0 &&
			    (s.flags & YMODEM_OPT_ACK_STALE_END)) {
					if (ack(&s))
						return YMODEM_ERR_IO;
					if (++tries >= max) {
						abort_xfer(&s);
						return YMODEM_ERR_TIMEOUT;
					}
					continue;
				}
				break;
			}
			if (r == PK_EOT) {
				/* A repeated EOT is no progress: count it, so a
				 * peer that only sends EOT cannot hold the
				 * receiver here for ever. */
				if (ack(&s))
					return YMODEM_ERR_IO;
				if (++tries >= max) {
					abort_xfer(&s);
					return YMODEM_ERR_TIMEOUT;
				}
				continue;
			}
			if (r == PK_CAN) {
				put1(&s, ACK);
				purge(&s);
				return YMODEM_ERR_ABORTED;
			}
			if (r == PK_IOERR)
				return YMODEM_ERR_IO;
			if (r != PK_TIMEOUT)
				purge(&s);
			if (++tries >= max) {
				abort_xfer(&s);
				return YMODEM_ERR_TIMEOUT;
			}
		}

		if (buf[0] == 0) { /* empty name: end of batch */
			return put1(&s, ACK) ? YMODEM_ERR_IO : YMODEM_OK;
		}
		if (parse_header(buf, len, name, sizeof name, &size) < 0) {
			abort_xfer(&s);
			return YMODEM_ERR_PROTOCOL;
		}
		sanitize(name);
		if (((s.flags & YMODEM_OPT_NO_EMPTY_FILES) && size == 0) ||
		    ((s.flags & YMODEM_OPT_SINGLE_FILE) && nfiles > 0)) {
			abort_xfer(&s);
			return YMODEM_ERR_REFUSED;
		}
		if (!*name || rx->open(rx->ctx, name, size) != 0) {
			abort_xfer(&s);
			return YMODEM_ERR_CALLBACK;
		}
		if (ack(&s)) {
			rx->close(rx->ctx, 0);
			return YMODEM_ERR_IO;
		}

		/* Data blocks */
		uint8_t expected = 1;
		long remaining = size;
		int got_first = 0, eot_seen = 0;
		unsigned dups = 0;
		tries = 0;
		ret = YMODEM_OK;

		for (;;) {
			if (!got_first && put1(&s, CRC_REQ)) {
				ret = YMODEM_ERR_IO;
				break;
			}
			int r = rx_packet(&s, buf, &len, &seq, s.timeout);
			/* The header has been accepted, so the sender is there
			 * and has its first data packet to send. Until it is in,
			 * every 'C' invites a fresh header/data attempt, but
			 * only as many as the retries of a packet: a sender that
			 * disappears now must fail the transfer, not hold it for
			 * the start budget, which may be unlimited. */
			unsigned limit = s.retries;

			if (r == PK_OK) {
				if (seq == expected) {
					size_t n = len;
					/* More data after the announced size:
					 * the stream is confused, so stop
					 * rather than silently accept it. */
					if (remaining == 0) {
						abort_xfer(&s);
						ret = YMODEM_ERR_PROTOCOL;
						break;
					}
					if (remaining >= 0 &&
					    (long)n > remaining)
						n = (size_t)remaining;
					if (n &&
					    rx->write(rx->ctx, buf, n) != 0) {
						abort_xfer(&s);
						ret = YMODEM_ERR_CALLBACK;
						break;
					}
					if (remaining >= 0)
						remaining -= (long)n;
					expected++;
					got_first = 1;
					eot_seen = 0;
					tries = 0;
					dups = 0;
					if (ack(&s)) {
						ret = YMODEM_ERR_IO;
						break;
					}
				} else if ((got_first &&
					    seq == (uint8_t)(expected - 1)) ||
					   (!got_first && seq == 0)) {
					/* Retransmission (our ACK was lost) or
					 * resent header. ACK it, but a sender
					 * that never makes progress must not be
					 * able to hold us here forever. */
					if (++dups >= s.retries) {
						abort_xfer(&s);
						ret = YMODEM_ERR_PROTOCOL;
						break;
					}
					if (ack(&s)) {
						ret = YMODEM_ERR_IO;
						break;
					}
				} else {
					/* Intact packet, wrong number: the
					 * stream is confused. Treat it like any
					 * other bad packet (drain, NAK, count
					 * a retry) rather than giving up on the
					 * first one. */
					purge(&s);
					if (++tries >= limit) {
						abort_xfer(&s);
						ret = YMODEM_ERR_PROTOCOL;
						break;
					}
					if (got_first && put1(&s, NAK)) {
						ret = YMODEM_ERR_IO;
						break;
					}
				}
			} else if (r == PK_EOT) {
				if (!eot_seen) {
					eot_seen = 1;
					if (put1(&s, NAK)) {
						ret = YMODEM_ERR_IO;
						break;
					}
				} else {
					/* The header announced a size; fewer
					 * bytes than that means the transfer
					 * was cut short. Never report a
					 * truncated file as a success. */
					if (remaining > 0) {
						abort_xfer(&s);
						ret = YMODEM_ERR_SHORT;
						break;
					}
					if (ack(&s))
						ret = YMODEM_ERR_IO;
					break; /* file done */
				}
			} else if (r == PK_CAN) {
				put1(&s, ACK);
				purge(&s);
				ret = YMODEM_ERR_ABORTED;
				break;
			} else if (r == PK_IOERR) {
				ret = YMODEM_ERR_IO;
				break;
			} else { /* timeout or bad packet */
				/* Whatever went wrong, the sender may still
				 * have bytes in flight (a late or stalled
				 * packet). NAKing over them puts the two ends a
				 * response out of step, so let the line go
				 * quiet first. */
				purge(&s);
				if (++tries >= limit) {
					abort_xfer(&s);
					ret = YMODEM_ERR_TIMEOUT;
					break;
				}
				if (got_first && put1(&s, NAK)) {
					ret = YMODEM_ERR_IO;
					break;
				}
			}
		}
		rx->close(rx->ctx, ret == YMODEM_OK);
		if (ret != YMODEM_OK)
			return ret;
		nfiles++;
	}
}

/* ---- sender ---- */

/* Wait for ACK; returns ACK, NAK, or <0 error. Stray 'C' bytes are skipped. */
static int wait_ack(sess_t *s)
{
	for (int i = 0; i < ACK_SKIP_MAX; i++) {
		uint8_t c;
		int r = s->io->read(s->io->ctx, &c, 1, s->timeout);
		if (r < 0)
			return YMODEM_ERR_IO;
		if (r == 0)
			return YMODEM_ERR_TIMEOUT;
		if (c == ACK || c == NAK)
			return c;
		if (c == CAN)
			return YMODEM_ERR_ABORTED;
	}
	return YMODEM_ERR_TIMEOUT;
}

/* Discard responses that have already arrived (non-blocking). Anything sitting
 * there before we send is stale -- a duplicated or late ACK/NAK/'C' -- and if
 * left it would be read as the answer to what we send next, leaving us one
 * response ahead of the receiver for the rest of the transfer. A CAN, though,
 * is a real abort and must not be swallowed. */
static int flush_in(sess_t *s)
{
	uint8_t b[FLUSH_CHUNK];
	for (int guard = 0; guard < FLUSH_MAX_READS; guard++) {
		int r = s->io->read(s->io->ctx, b, sizeof b, 0);
		if (r < 0)
			return YMODEM_ERR_IO;
		if (r == 0)
			return 0;
		for (int i = 0; i < r; i++)
			if (b[i] == CAN)
				return YMODEM_ERR_ABORTED;
	}
	return 0;
}

static int send_reliable(sess_t *s, uint8_t seq, const uint8_t *d, size_t n)
{
	for (unsigned t = 0; t < s->retries; t++) {
		int r = flush_in(s);
		if (r)
			return r;
		r = tx_packet(s, seq, d, n);
		if (r)
			return r;
		r = wait_ack(s);
		if (r == ACK)
			return 0;
		if (r == YMODEM_ERR_ABORTED || r == YMODEM_ERR_IO)
			return r;
		if (r == YMODEM_ERR_TIMEOUT)
			purge(s);
	}
	cancel(s);
	return YMODEM_ERR_TIMEOUT;
}

/* Wait for the receiver's 'C'. */
static int wait_crc(sess_t *s, unsigned tries)
{
	while (tries--) {
		uint8_t c;
		int r = s->io->read(s->io->ctx, &c, 1, s->timeout);
		if (r < 0)
			return YMODEM_ERR_IO;
		if (r == 0)
			continue;
		if (c == CRC_REQ)
			return 0;
		if (c == CAN)
			return YMODEM_ERR_ABORTED;
	}
	return YMODEM_ERR_TIMEOUT;
}

int ymodem_send(const ymodem_io_t *io, const ymodem_tx_t *tx,
		const ymodem_opts_t *opts)
{
	sess_t s;
	uint8_t buf[PKT_LARGE];
	sess_init(&s, io, opts);

	int r = wait_crc(&s, s.start);
	if (r)
		return r;

	for (;;) {
		char name[YMODEM_MAX_FILENAME];
		long size = 0;
		int more = tx->next(tx->ctx, name, sizeof name, &size);
		if (more < 0) {
			cancel(&s);
			return YMODEM_ERR_CALLBACK;
		}

		/* An all-zero 128-byte block 0 means "no more files". */
		memset(buf, 0, PKT_SMALL);
		if (more == 0) { /* end of batch */
			r = send_reliable(&s, 0, buf, PKT_SMALL);
			/* Every file has already been sent and ACKed. lrzsz's
			 * rz sometimes exits right after requesting this final
			 * header and never ACKs it, so a silent peer here is
			 * not a failed transfer. Real errors (abort, I/O) are
			 * still reported. */
			return r == YMODEM_ERR_TIMEOUT ? YMODEM_OK : r;
		}

		size_t nl = strlen(name);
		/* "size mtime mode": mtime/mode 0 = unspecified. Some receivers
		 * (lrzsz) read all fields without checking, so always send
		 * them. */
		int w = snprintf((char *)buf + nl + 1, sizeof buf - nl - 1,
				 "%ld 0 0", size);
		/* Header: name, NUL, size string, NUL. Use a 1024-byte block 0
		 * only if it does not fit in 128. */
		size_t hl = nl + 1 + (size_t)w + 1;
		if (hl > PKT_SMALL) {
			if (hl > PKT_LARGE) {
				cancel(&s);
				return YMODEM_ERR_PROTOCOL;
			}
			memset(buf, 0, PKT_LARGE);
		}
		memcpy(buf, name, nl);
		snprintf((char *)buf + nl + 1, sizeof buf - nl - 1, "%ld 0 0",
			 size);
		r = send_reliable(&s, 0, buf,
				  hl > PKT_SMALL ? PKT_LARGE : PKT_SMALL);
		if (r)
			return r;
		if ((r = wait_crc(&s, s.retries)))
			return r;

		uint8_t seq = 1;
		for (;;) {
			size_t got = 0;
			while (got < PKT_LARGE) {
				long n = tx->read(tx->ctx, buf + got,
						  PKT_LARGE - got);
				if (n < 0) {
					cancel(&s);
					return YMODEM_ERR_CALLBACK;
				}
				if (n == 0)
					break;
				got += (size_t)n;
			}
			if (got == 0)
				break;
			/* Use the small block for a short tail, else a full 1K
			 * block. */
			size_t bs = got <= PKT_SMALL ? PKT_SMALL : PKT_LARGE;
			memset(buf + got, PAD, bs - got);
			if ((r = send_reliable(&s, seq++, buf, bs)))
				return r;
		}

		/* EOT handshake: NAK first, then ACK (accept an immediate ACK
		 * too). */
		int done = 0;
		for (unsigned t = 0; t < s.retries && !done; t++) {
			if ((r = flush_in(&s)))
				return r;
			if (put1(&s, EOT))
				return YMODEM_ERR_IO;
			r = wait_ack(&s);
			if (r == ACK)
				done = 1;
			else if (r == NAK) {
				if (put1(&s, EOT))
					return YMODEM_ERR_IO;
				r = wait_ack(&s);
				if (r == ACK)
					done = 1;
			}
			if (r == YMODEM_ERR_ABORTED || r == YMODEM_ERR_IO)
				return r;
		}
		if (!done) {
			cancel(&s);
			return YMODEM_ERR_TIMEOUT;
		}
		if ((r = wait_crc(&s, s.retries)))
			return r;
	}
}
