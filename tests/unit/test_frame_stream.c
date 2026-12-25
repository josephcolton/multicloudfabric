/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <string.h>

#include "network/transport/frame_stream.h"

static int failures;
#define CHECK(x) \
    ((x) ? (void)0 : (void)(failures++, printf("line %d: %s\n", __LINE__, #x)))

static mcf_stream a, b;

static void put_header(mcf_stream *s, uint32_t n)
{
    uint8_t h[4] = {(uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
    size_t room;
    memcpy(mcf_stream_space(s, &room), h, 4);
    mcf_stream_commit(s, 4);
}

int main(void)
{
    uint8_t frame[MCF_FRAME_MAX + 1];
    const uint8_t *f;
    size_t n, room;
    for (size_t i = 0; i < sizeof frame; i++)
        frame[i] = (uint8_t)(i * 7);

    /* Two joined frames arriving one byte at a time come out whole. */
    CHECK(mcf_stream_put_frame(&a, frame, 60));
    CHECK(mcf_stream_put_frame(&a, frame, MCF_FRAME_MAX));
    size_t seen = 0, sizes[2] = {60, MCF_FRAME_MAX};
    while (mcf_stream_queued(&a)) {
        *mcf_stream_space(&b, &room) = *mcf_stream_head(&a);
        mcf_stream_commit(&b, 1);
        mcf_stream_consume(&a, 1);
        if (mcf_stream_peek_frame(&b, &f, &n) == MCF_FRAME_READY) {
            CHECK(seen < 2 && n == sizes[seen] && memcmp(f, frame, n) == 0);
            mcf_stream_consume(&b, MCF_FRAME_HEADER + n);
            seen++;
        }
    }
    CHECK(seen == 2 && mcf_stream_queued(&b) == 0);

    /* Impossible lengths are rejected as soon as the header arrives. */
    uint32_t bad[] = {0, MCF_FRAME_MIN - 1, MCF_FRAME_LARGEST + 1, 0xFFFFFFFFu};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        mcf_stream_reset(&a);
        put_header(&a, bad[i]);
        CHECK(mcf_stream_peek_frame(&a, &f, &n) == MCF_FRAME_INVALID);
    }
    mcf_stream_reset(&a);
    CHECK(!mcf_stream_put_frame(&a, frame, MCF_FRAME_MIN - 1));
    CHECK(!mcf_stream_put_frame(&a, frame, MCF_FRAME_MAX + 1));

    /* One that is too big can be skipped, and the next is read as usual. */
    mcf_stream_reset(&a);
    put_header(&a, MCF_FRAME_LARGEST);
    for (size_t left = MCF_FRAME_LARGEST; left; left -= n) {
        CHECK(mcf_stream_peek_frame(&a, &f, &n) == MCF_FRAME_PARTIAL);
        n = left < 1000 ? left : 1000;
        memset(mcf_stream_space(&a, &room), 7, n);
        mcf_stream_commit(&a, n);
    }
    CHECK(mcf_stream_put_frame(&a, frame, 60));
    CHECK(mcf_stream_peek_frame(&a, &f, &n) == MCF_FRAME_TOO_BIG && n == MCF_FRAME_LARGEST);
    mcf_stream_consume(&a, MCF_FRAME_HEADER + n);
    CHECK(mcf_stream_peek_frame(&a, &f, &n) == MCF_FRAME_READY && n == 60 && !memcmp(f, frame, n));
    mcf_stream_reset(&a);

    /* A full stream refuses frames, then recovers with its data intact. */
    size_t count = 0;
    while (mcf_stream_put_frame(&a, frame, 1000))
        count++;
    CHECK(count == MCF_STREAM_CAPACITY / 1004);
    for (size_t i = 0; i < 100000; i++) {
        CHECK(mcf_stream_peek_frame(&a, &f, &n) == MCF_FRAME_READY && n == 1000 &&
              memcmp(f, frame, n) == 0);
        mcf_stream_consume(&a, MCF_FRAME_HEADER + n);
        while (mcf_stream_put_frame(&a, frame, 1000)) {}
        if (failures)
            break;
    }
    puts(failures ? "FAILED" : "passed");
    return failures != 0;
}
