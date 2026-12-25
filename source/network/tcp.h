/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_TCP_H
#define MCF_TCP_H

#include <stddef.h>
#include <stdint.h>

#include "topology/topology.h"

/*
 * A small TCP for traffic hosts. It knows nothing of packets around its own, has no
 * clock, and what it carries is only zeros. A sender (mcf_tcp) opens a connection and
 * sends as fast as its congestion control allows; a sink accepts one, and takes everything.
 *
 * All algorithms begin in slow start and see a loss by later packets that arrive, or
 * else by a timeout. Tahoe then begins anew with one packet, and sends again all that
 * was not acknowledged. Reno halves its window, and CUBIC (RFC 9438) lowers it to 70%;
 * both send only what was lost, as told by selective acknowledgments.
 */
typedef struct {
    uint32_t seq, ack;
    uint16_t window;
    uint8_t flags;
    uint8_t options[40];
    size_t option_bytes, data; /* so many zeros follow */
} mcf_segment;
enum { MCF_FIN = 1, MCF_SYN = 2, MCF_RST = 4, MCF_ACK = 16, MCF_TCP_HEADER = 20 };

/* What was counted, which goes on when a connection is made anew. Bytes are of whole frames. */
typedef struct {
    uint64_t sent, sent_bytes, arrived, arrived_bytes, resent, timeouts;
    uint64_t data;     /* acknowledged, without headers */
    uint64_t delay_us; /* the round trips of all that arrived, together */
} mcf_tcp_counts;

typedef enum { MCF_TCP_OPENING, MCF_TCP_OPEN, MCF_TCP_FINISHING, MCF_TCP_FINISHED, MCF_TCP_BROKEN } mcf_tcp_state;

/* The windows are in packets. */
typedef struct {
    int64_t time;
    float window, threshold, rtt_ms; /* threshold: where slow start ends, or -1 if it is not known yet */
} mcf_tcp_moment;

typedef struct mcf_tcp mcf_tcp;

/* 'total' is the data to send, or 0 to go on; 'rate' limits it, unless it is 0. */
mcf_tcp *mcf_tcp_new(mcf_tcp_kind kind, unsigned mss, uint64_t total, uint64_t rate_bps, uint32_t first,
                     mcf_tcp_counts *counts, int64_t now);
void mcf_tcp_free(mcf_tcp *t);
mcf_tcp_state mcf_tcp_state_of(const mcf_tcp *t);
const char *mcf_tcp_phase(const mcf_tcp *t);
void mcf_tcp_change(mcf_tcp *t, uint64_t total, uint64_t rate_bps);
void mcf_tcp_shrink(mcf_tcp *t, unsigned mss); /* larger ones do not get through */

int mcf_tcp_abort(const mcf_tcp *t, mcf_segment *out); /* breaks it off; returns 1 if there is a segment to send */

int64_t mcf_tcp_next(const mcf_tcp *t); /* when it has something to do, or INT64_MAX */
/* Does that. Returns 1 if there is a segment to send. */
int mcf_tcp_run(mcf_tcp *t, int64_t now, mcf_segment *out);
/* A segment for it: 'tcp' is the header, with 'data' bytes after it and its options. */
void mcf_tcp_hear(mcf_tcp *t, const uint8_t *tcp, size_t header, size_t data, int64_t now);

mcf_tcp_moment mcf_tcp_now(const mcf_tcp *t, int64_t now);
/* The moments after 'since', oldest first. Returns how many there are, at most 'most'. */
enum { MCF_TCP_MOMENTS = 2400 };
int mcf_tcp_past(const mcf_tcp *t, int64_t since, mcf_tcp_moment *out, int most);

typedef struct mcf_tcp_sink mcf_tcp_sink;

mcf_tcp_sink *mcf_tcp_sink_new(unsigned mss, uint32_t first);
void mcf_tcp_sink_free(mcf_tcp_sink *k);
/* These return 1 if there is a segment to send back. */
int mcf_tcp_sink_hear(mcf_tcp_sink *k, const uint8_t *tcp, size_t header, size_t data, int64_t now, mcf_segment *out);
int mcf_tcp_sink_run(mcf_tcp_sink *k, mcf_segment *out);
int64_t mcf_tcp_sink_next(const mcf_tcp_sink *k); /* when to call that, or INT64_MAX */
int mcf_tcp_sink_done(const mcf_tcp_sink *k, int64_t now); /* it can be forgotten */

#endif
