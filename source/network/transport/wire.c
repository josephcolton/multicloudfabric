/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/transport/wire.h"

#include <stdlib.h>

#include "network/transport/frame_stream.h"
#include "platform/net.h"

typedef struct {
    mcf_socket listener, peer;
    mcf_stream in, out;
    mcf_wire_stats stats;
} wire_end;

struct mcf_wire {
    wire_end end[2];
};

mcf_wire *mcf_wire_open(uint16_t ports[2])
{
    mcf_wire *w = calloc(1, sizeof *w);
    if (!w)
        return NULL;
    for (int i = 0; i < 2; i++)
        w->end[i].listener = w->end[i].peer = MCF_NO_SOCKET;
    for (int i = 0; i < 2; i++) {
        w->end[i].listener = mcf_net_listen(&ports[i]);
        if (w->end[i].listener == MCF_NO_SOCKET) {
            mcf_wire_close(w);
            return NULL;
        }
    }
    return w;
}

void mcf_wire_close(mcf_wire *w)
{
    if (!w)
        return;
    for (int i = 0; i < 2; i++) {
        mcf_net_close(w->end[i].peer);
        mcf_net_close(w->end[i].listener);
    }
    free(w);
}

mcf_wire_stats mcf_wire_get_stats(const mcf_wire *w, int end)
{
    mcf_wire_stats stats = w->end[end].stats;
    stats.connected = w->end[end].peer != MCF_NO_SOCKET;
    return stats;
}

static void unplug(wire_end *e)
{
    mcf_net_close(e->peer);
    e->peer = MCF_NO_SOCKET;
    mcf_stream_reset(&e->in);
    mcf_stream_reset(&e->out);
}

static void receive(wire_end *e)
{
    size_t available;
    uint8_t *space = mcf_stream_space(&e->in, &available);
    if (available == 0)
        return;
    int n = mcf_net_receive(e->peer, space, available);
    if (n > 0)
        mcf_stream_commit(&e->in, (size_t)n);
    else if (n == MCF_IO_CLOSED)
        unplug(e);
}

/* Moves whole frames across, stopping when the far side has no room. */
static void forward(wire_end *from, wire_end *to)
{
    const uint8_t *frame;
    size_t length;
    while (from->peer != MCF_NO_SOCKET) {
        mcf_frame_result r = mcf_stream_peek_frame(&from->in, &frame, &length);
        if (r == MCF_FRAME_PARTIAL)
            return;
        if (r == MCF_FRAME_INVALID) {
            from->stats.bad_streams++;
            unplug(from);
            return;
        }
        if (to->peer == MCF_NO_SOCKET || r == MCF_FRAME_TOO_BIG) {
            from->stats.dropped++;
        } else if (mcf_stream_put_frame(&to->out, frame, length)) {
            to->stats.frames_out++;
            to->stats.bytes_out += length;
        } else {
            return;
        }
        from->stats.frames_in++;
        from->stats.bytes_in += length;
        mcf_stream_consume(&from->in, MCF_FRAME_HEADER + length);
    }
}

static void transmit(wire_end *e)
{
    while (e->peer != MCF_NO_SOCKET && mcf_stream_queued(&e->out) > 0) {
        int n = mcf_net_send(e->peer, mcf_stream_head(&e->out),
                             mcf_stream_queued(&e->out));
        if (n > 0)
            mcf_stream_consume(&e->out, (size_t)n);
        else if (n == MCF_IO_CLOSED)
            unplug(e);
        else
            return;
    }
}

int mcf_wire_run_once(mcf_wire *w, int timeout_ms)
{
    mcf_pollfd fds[2];
    for (int i = 0; i < 2; i++) {
        wire_end *e = &w->end[i];
        int plugged = e->peer != MCF_NO_SOCKET;
        size_t available = 1;
        if (plugged)
            mcf_stream_space(&e->in, &available);
        /* An unplugged end waits for a connection. A plugged end leaves its
         * listener alone, so a second VM waits until the first disconnects. */
        fds[i].fd = plugged ? e->peer : e->listener;
        fds[i].events = 0;
        fds[i].revents = 0;
        if (available > 0)
            fds[i].events |= POLLIN;
        if (plugged && mcf_stream_queued(&e->out) > 0)
            fds[i].events |= POLLOUT;
    }
    if (mcf_net_poll(fds, 2, timeout_ms) < 0)
        return 0;

    for (int i = 0; i < 2; i++) {
        wire_end *e = &w->end[i];
        if (!fds[i].revents)
            continue;
        if (e->peer == MCF_NO_SOCKET)
            e->peer = mcf_net_accept(e->listener);
        else if (fds[i].revents & (POLLIN | POLLHUP | POLLERR))
            receive(e);
    }
    /* Transmit first to make room, then again to send new frames at once. */
    for (int pass = 0; pass < 2; pass++) {
        transmit(&w->end[0]);
        transmit(&w->end[1]);
        if (pass == 0) {
            forward(&w->end[0], &w->end[1]);
            forward(&w->end[1], &w->end[0]);
        }
    }
    return 1;
}
