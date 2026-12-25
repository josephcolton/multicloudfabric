/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_FRAME_STREAM_H
#define MCF_FRAME_STREAM_H

#include <stddef.h>
#include <stdint.h>

/*
 * QEMU's "stream" network backend sends each Ethernet frame over TCP as a
 * 32-bit big-endian length followed by the frame. TCP may split or join
 * these at any point, so received bytes are buffered until a frame is whole.
 */
#define MCF_FRAME_HEADER 4u
#define MCF_FRAME_MIN 14u    /* Ethernet header */
#define MCF_FRAME_MAX 9018u  /* 9000-byte MTU + Ethernet header + VLAN tag */
/* What a guest may send if somebody raised its MTU: 65535 and the same headers. */
#define MCF_FRAME_LARGEST 65553u
#define MCF_STREAM_CAPACITY (256u * 1024u)

/* A bounded byte queue: write at the tail, consume from the head. */
typedef struct {
    size_t head, tail;
    uint8_t data[MCF_STREAM_CAPACITY];
} mcf_stream;

typedef enum {
    MCF_FRAME_READY,    /* a whole frame is available */
    MCF_FRAME_TOO_BIG,  /* the same, but larger than MCF_FRAME_MAX: skip it */
    MCF_FRAME_PARTIAL,  /* more bytes are needed */
    MCF_FRAME_INVALID   /* impossible length: the connection is unusable */
} mcf_frame_result;

void mcf_stream_reset(mcf_stream *s);

/* Contiguous free space at the tail, moving queued data if that helps. */
uint8_t *mcf_stream_space(mcf_stream *s, size_t *available);
void mcf_stream_commit(mcf_stream *s, size_t length);
void mcf_stream_consume(mcf_stream *s, size_t length);
size_t mcf_stream_queued(const mcf_stream *s);
const uint8_t *mcf_stream_head(const mcf_stream *s);

/* Looks at the next frame without consuming it. On READY or TOO_BIG, *frame points into
 * the stream and stays valid until the stream is next changed. To consume the
 * frame, call mcf_stream_consume with MCF_FRAME_HEADER + *length. */
mcf_frame_result mcf_stream_peek_frame(const mcf_stream *s,
                                       const uint8_t **frame, size_t *length);

/* Appends a frame with its header. Returns 0 if it does not fit. */
int mcf_stream_put_frame(mcf_stream *s, const uint8_t *frame, size_t length);

#endif
