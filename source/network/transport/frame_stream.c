/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/transport/frame_stream.h"

#include <string.h>

void mcf_stream_reset(mcf_stream *s) { s->head = s->tail = 0; }

size_t mcf_stream_queued(const mcf_stream *s) { return s->tail - s->head; }

const uint8_t *mcf_stream_head(const mcf_stream *s) { return s->data + s->head; }

uint8_t *mcf_stream_space(mcf_stream *s, size_t *available)
{
    if (s->head == s->tail) {
        s->head = s->tail = 0;
    } else if (s->head >= MCF_STREAM_CAPACITY / 2) {
        /* Compact only once half is used, so the copying cost stays small. */
        memmove(s->data, s->data + s->head, s->tail - s->head);
        s->tail -= s->head;
        s->head = 0;
    }
    *available = MCF_STREAM_CAPACITY - s->tail;
    return s->data + s->tail;
}

void mcf_stream_commit(mcf_stream *s, size_t length) { s->tail += length; }

void mcf_stream_consume(mcf_stream *s, size_t length) { s->head += length; }

mcf_frame_result mcf_stream_peek_frame(const mcf_stream *s,
                                       const uint8_t **frame, size_t *length)
{
    const uint8_t *p = s->data + s->head;
    size_t queued = mcf_stream_queued(s);
    if (queued < MCF_FRAME_HEADER)
        return MCF_FRAME_PARTIAL;
    size_t n = ((size_t)p[0] << 24) | ((size_t)p[1] << 16) |
               ((size_t)p[2] << 8) | (size_t)p[3];
    if (n < MCF_FRAME_MIN || n > MCF_FRAME_LARGEST)
        return MCF_FRAME_INVALID;
    if (queued - MCF_FRAME_HEADER < n)
        return MCF_FRAME_PARTIAL;
    *frame = p + MCF_FRAME_HEADER;
    *length = n;
    return n > MCF_FRAME_MAX ? MCF_FRAME_TOO_BIG : MCF_FRAME_READY;
}

int mcf_stream_put_frame(mcf_stream *s, const uint8_t *frame, size_t length)
{
    size_t available;
    if (length < MCF_FRAME_MIN || length > MCF_FRAME_MAX)
        return 0;
    uint8_t *p = mcf_stream_space(s, &available);
    if (available < MCF_FRAME_HEADER + length)
        return 0;
    p[0] = (uint8_t)(length >> 24);
    p[1] = (uint8_t)(length >> 16);
    p[2] = (uint8_t)(length >> 8);
    p[3] = (uint8_t)length;
    memcpy(p + MCF_FRAME_HEADER, frame, length);
    mcf_stream_commit(s, MCF_FRAME_HEADER + length);
    return 1;
}
