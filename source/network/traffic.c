/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/traffic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "network/packet.h"

enum {
    MAGIC = 0x4D434654, STAMP = 24, /* what a packet carries: magic, id, number and time */
    PING_ID = 0x5400, FIRST_PORT = 30000, /* and then one for each stream */
    WARM_NS = 1000000000, LATE_NS = 100000000, NOTE_NS = 2000000000,
    PAST = 16 /* ticks */, SINKS = 256, TCP_LATE_NS = 2000000
};

typedef struct {
    int used;
    mcf_flow_status now;
    uint32_t id; /* another each time it is started, so that late packets do not count */
    uint32_t dest;
    int iface;
    int64_t base, started, ended;
    uint64_t base_bytes;    /* sent since 'base' */
    uint64_t expected, gaps; /* the next number, and how many were skipped */
    uint64_t past[PAST];    /* how many had been sent at the last ticks */
    int64_t past_at[PAST];
    int past_next;
    unsigned mtu;           /* of the way there, or 0 if not known */
    int64_t trouble_at, skipped;
    const char *trouble;
    mcf_tcp *tcp; /* while it is on */
    mcf_tcp_counts counts;
    uint64_t tcp_before; /* data that connections before this one carried */
} stream;

/* A connection to a listener. */
typedef struct {
    mcf_tcp_sink *tcp; /* or NULL if the slot is free */
    int device, listener;
    uint32_t from, to;
    unsigned from_port, port;
} sink;

_Static_assert(MCF_MAX_STREAMS <= 256, "the last byte of an id is enough");

struct mcf_traffic {
    const mcf_topology *t;
    mcf_traffic_callbacks callbacks;
    stream streams[MCF_MAX_STREAMS];
    struct { int used; mcf_listener_status now; } listeners[MCF_MAX_LISTENERS];
    sink sinks[SINKS];
    int64_t next[MCF_MAX_STREAMS], sink_next[SINKS]; /* when each has to do something, apart so that they are quick to look through */
    int soonest; /* the first of them, or -1 if that has to be looked up; sinks come after the streams */
    int64_t first; /* when that is */
    int stream_top, listener_top, sink_top; /* no slot from here on is used */
    uint32_t next_id;
    uint8_t packet[MCF_ETH_MAX];
};

static void put64(uint8_t *p, uint64_t v)
{
    mcf_put32(p, (uint32_t)(v >> 32));
    mcf_put32(p + 4, (uint32_t)v);
}
static int64_t later(int64_t a, int64_t b) { return a > b ? a : b; }
static uint64_t get64(const uint8_t *p) { return (uint64_t)mcf_get32(p) << 32 | mcf_get32(p + 4); }

static void set_next(mcf_traffic *x, const stream *s, int64_t next)
{
    x->next[s - x->streams] = next;
    x->soonest = -1;
}

/* The last byte says which stream it is. */
static uint32_t new_id(mcf_traffic *x, const stream *s) { return ++x->next_id << 8 | (uint32_t)(s - x->streams); }

static int iface_of(const mcf_topology *t, int device)
{
    for (int i = 0; i < t->iface_count; i++)
        if (t->ifaces[i].device == device)
            return i;
    return -1;
}

/* Traffic must stay in the network, so it is never sent to other addresses. */
static int is_inside(const mcf_topology *t, uint32_t ip)
{
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (x->address && !((x->address ^ ip) & x->mask))
            return 1;
    }
    return 0;
}

static int device_at(const mcf_topology *t, uint32_t ip)
{
    for (int i = 0; i < t->iface_count; i++)
        if (t->ifaces[i].address == ip)
            return t->ifaces[i].device;
    return -1;
}

static unsigned port_of(const mcf_traffic *x, const stream *s)
{
    /* For TCP another each time, as the other end may remember the connection before. */
    const unsigned more = s->now.set.type == MCF_FLOW_TCP ? (s->id >> 8) % 64 * 256 : 0;
    return s->now.set.from_port ? s->now.set.from_port : FIRST_PORT + more + (unsigned)(s - x->streams);
}

/* --- Starting and stopping ------------------------------------------------------ */

static void send_packet(mcf_traffic *x, stream *s, int icmp, size_t size, uint64_t number, int64_t now)
{
    uint8_t *p = x->packet, *l4 = p + MCF_ETH + MCF_IP_HEADER;
    size_t length = size - MCF_ETH - MCF_IP_HEADER;
    int slot = (int)(s - x->streams);
    mcf_put32(l4 + 8, MAGIC);
    mcf_put32(l4 + 12, s->id);
    put64(l4 + 16, number);
    put64(l4 + 24, (uint64_t)now);
    if (icmp) {
        l4[0] = 8;
        l4[1] = 0;
        mcf_put16(l4 + 2, 0);
        mcf_put16(l4 + 4, (uint32_t)(PING_ID + slot));
        mcf_put16(l4 + 6, (uint32_t)(number & 0xFFFF));
        mcf_put16(l4 + 2, mcf_checksum(mcf_sum(0, l4, 8 + STAMP))); /* the rest is zeros */
    } else {
        mcf_put16(l4, port_of(x, s));
        mcf_put16(l4 + 2, s->now.set.port);
        mcf_put16(l4 + 4, (uint32_t)length);
        mcf_put16(l4 + 6, 0); /* no checksum, which IPv4 allows */
    }
    static const uint8_t nobody[6] = {0};
    mcf_ip_header(p, nobody, nobody, icmp ? MCF_ICMP : MCF_UDP, x->t->ifaces[s->iface].address, s->dest, length);
    mcf_put16(p + 20, 0x4000); /* whoever cannot pass it on must say so, and not split it */
    x->callbacks.send(x->callbacks.context, s->iface, p, size);
}

static size_t frame_size(const mcf_traffic *x, const stream *s);

static void send_segment(mcf_traffic *x, int iface, uint32_t to, unsigned from_port, unsigned port, const mcf_segment *g)
{
    /* Answers go out while something else may still be on its way out, so they have their own space. */
    uint8_t small[MCF_ETH + MCF_IP_HEADER + MCF_TCP_HEADER + sizeof g->options] = {0}, *p = g->data ? x->packet : small;
    uint8_t *tcp = p + MCF_ETH + MCF_IP_HEADER;
    const size_t header = MCF_TCP_HEADER + g->option_bytes, length = header + g->data;
    const uint32_t from = x->t->ifaces[iface].address;
    mcf_put16(tcp, from_port);
    mcf_put16(tcp + 2, port);
    mcf_put32(tcp + 4, g->seq);
    mcf_put32(tcp + 8, g->ack);
    tcp[12] = (uint8_t)(header / 4 << 4);
    tcp[13] = g->flags;
    mcf_put16(tcp + 14, g->window);
    mcf_put32(tcp + 16, 0);
    memcpy(tcp + MCF_TCP_HEADER, g->options, g->option_bytes);
    if (g->data) /* the rest is zeros, but for what other packets left at the start */
        memset(tcp + header, 0, g->data < STAMP + 8 ? g->data : STAMP + 8);
    static const uint8_t nobody[6] = {0};
    mcf_ip_header(p, nobody, nobody, MCF_TCP, from, to, length);
    mcf_put16(tcp + 16, mcf_checksum(mcf_sum(mcf_sum((uint32_t)(MCF_TCP + length), p + 26, 8), tcp, header)));
    mcf_put16(p + 20, 0x4000);
    x->callbacks.send(x->callbacks.context, iface, p, MCF_ETH + MCF_IP_HEADER + length);
}

static void open_tcp(mcf_traffic *x, stream *s, int64_t now)
{
    const mcf_flow *set = &s->now.set;
    mcf_tcp_free(s->tcp);
    s->tcp = NULL;
    s->id = new_id(x, s);
    if (set->total && s->counts.data >= set->total)
        return;
    s->tcp = mcf_tcp_new(set->tcp, (unsigned)frame_size(x, s) - MCF_ETH - MCF_IP_HEADER - MCF_TCP_HEADER,
                         set->total ? set->total - s->counts.data : 0, set->rate_bps, s->id * 2654435761u, &s->counts, now);
    set_next(x, s, s->tcp ? mcf_tcp_next(s->tcp) : INT64_MAX);
}

/* Finds out where to send, and pings there first. Without that, the first packets
 * would be lost while everybody on the way asks for MAC addresses. */
static void look_up(mcf_traffic *x, stream *s, int64_t now)
{
    mcf_flow_status *n = &s->now;
    uint32_t dest = x->callbacks.find(x->callbacks.context, n->set.to);
    if (!dest || !is_inside(x->t, dest) || x->t->ifaces[s->iface].address == dest) {
        n->note = !dest ? "the address of the destination is not known yet" :
                  !is_inside(x->t, dest) ? "the destination is not in this network" : "it cannot send to itself";
        n->state = MCF_STREAM_WAITING;
        set_next(x, s, INT64_MAX);
        return;
    }
    int device = device_at(x->t, dest);
    n->known = n->set.type != MCF_FLOW_UDP || (device >= 0 && x->t->devices[device].type == MCF_TRAFFIC);
    n->note = "";
    n->state = MCF_STREAM_WAITING;
    s->dest = dest;
    if (n->set.type == MCF_FLOW_TCP) {
        open_tcp(x, s, now);
        return;
    }
    set_next(x, s, now + WARM_NS);
    send_packet(x, s, 1, MCF_ETH + 64, UINT64_MAX, now);
}

static void start(mcf_traffic *x, stream *s, int64_t now)
{
    mcf_flow set = s->now.set;
    mcf_tcp_free(s->tcp);
    memset(s, 0, sizeof *s);
    s->used = 1;
    s->now.set = set;
    s->now.note = "";
    s->id = new_id(x, s);
    s->iface = iface_of(x->t, set.device);
    if (s->iface < 0) {
        s->now.note = "it has no address";
        set_next(x, s, INT64_MAX);
        return;
    }
    look_up(x, s, now);
}

static void stop(mcf_traffic *x, stream *s, mcf_flow_state state, int64_t now)
{
    if (s->now.state == MCF_STREAM_RUNNING)
        s->ended = now;
    if (s->now.state == MCF_STREAM_RUNNING || s->now.state == MCF_STREAM_WAITING)
        s->now.state = state;
    set_next(x, s, INT64_MAX);
    if (s->tcp && state == MCF_STREAM_OFF && mcf_tcp_state_of(s->tcp) != MCF_TCP_FINISHED) {
        mcf_segment end;
        if (mcf_tcp_abort(s->tcp, &end))
            send_segment(x, s->iface, s->dest, port_of(x, s), s->now.set.port, &end);
    }
    if (state == MCF_STREAM_OFF) {
        s->now.tcp = (mcf_tcp_moment){0};
        mcf_tcp_free(s->tcp);
        s->tcp = NULL;
    }
}

static stream *find_stream(mcf_traffic *x, int device, const char *name)
{
    for (int i = 0; i < MCF_MAX_STREAMS; i++)
        if (x->streams[i].used && x->streams[i].now.set.device == device && !strcmp(x->streams[i].now.set.name, name))
            return &x->streams[i];
    return NULL;
}

static int is_named(const mcf_listener *l, const char *name)
{
    char own[16];
    snprintf(own, sizeof own, "%s/%u", l->tcp ? "tcp" : "udp", l->port);
    return !strcmp(own, name);
}

const char *mcf_traffic_add_stream(mcf_traffic *x, const mcf_flow *set, int64_t now)
{
    stream *s = find_stream(x, set->device, set->name);
    if (!s) {
        for (int i = 0; i < MCF_MAX_STREAMS && !s; i++)
            if (!x->streams[i].used)
                s = &x->streams[i];
        if (!s)
            return "there are too many streams";
        memset(s, 0, sizeof *s);
        s->used = 1;
        s->now.note = "";
        set_next(x, s, INT64_MAX);
        if (s - x->streams >= x->stream_top)
            x->stream_top = (int)(s - x->streams) + 1;
    }
    const mcf_flow was = s->now.set;
    const int on = s->now.state == MCF_STREAM_RUNNING || s->now.state == MCF_STREAM_WAITING;
    s->now.set = *set;
    if (on && (was.type != set->type || was.tcp != set->tcp || (set->type == MCF_FLOW_TCP && was.size != set->size) || was.port != set->port || was.from_port != set->from_port || strcmp(was.to, set->to) != 0)) {
        start(x, s, now);
    } else if (on && s->tcp) {
        /* What earlier connections sent does not count for this one. */
        const uint64_t before = was.total ? s->tcp_before : 0;
        mcf_tcp_change(s->tcp, set->total > before ? set->total - before : set->total ? 1 : 0, set->rate_bps);
        set_next(x, s, now);
    } else if (s->now.state == MCF_STREAM_RUNNING) { /* only its pace is another */
        s->base = now;
        s->base_bytes = 0;
        set_next(x, s, now);
    } else if (!on && set->at_start) {
        start(x, s, now);
    }
    return NULL;
}

const char *mcf_traffic_add_listener(mcf_traffic *x, const mcf_listener *set)
{
    int slot = -1;
    for (int i = MCF_MAX_LISTENERS - 1; i >= 0; i--)
        if (!x->listeners[i].used)
            slot = i;
    for (int i = 0; i < MCF_MAX_LISTENERS; i++)
        if (x->listeners[i].used && x->listeners[i].now.set.device == set->device && x->listeners[i].now.set.port == set->port &&
            x->listeners[i].now.set.tcp == set->tcp) {
            x->listeners[i].now.set = *set;
            x->listeners[i].now.on |= set->at_start;
            return NULL;
        }
    if (slot < 0)
        return "there are too many listeners";
    x->listeners[slot].used = 1;
    if (slot >= x->listener_top)
        x->listener_top = slot + 1;
    x->listeners[slot].now = (mcf_listener_status){.set = *set, .on = set->at_start};
    return NULL;
}

static void free_sink(mcf_traffic *x, sink *k)
{
    mcf_tcp_sink_free(k->tcp);
    k->tcp = NULL;
    x->sink_next[k - x->sinks] = INT64_MAX;
    x->soonest = -1;
}

/* Those of a listener. The other ends find out when they send the next packet. */
static void close_sinks(mcf_traffic *x, int listener)
{
    for (int i = 0; i < x->sink_top; i++)
        if (x->sinks[i].tcp && x->sinks[i].listener == listener)
            free_sink(x, &x->sinks[i]);
}

const char *mcf_traffic_switch(mcf_traffic *x, int device, const char *name, int on, int64_t now)
{
    int found = 0;
    /* First those that listen, so that nothing comes before them. */
    for (int i = 0; i < MCF_MAX_LISTENERS; i++) {
        mcf_listener_status *l = &x->listeners[i].now;
        if (!x->listeners[i].used || (device >= 0 && l->set.device != device) || (name && !is_named(&l->set, name)))
            continue;
        found = 1;
        if (on && !l->on)
            *l = (mcf_listener_status){.set = l->set};
        l->on = on;
        if (!on)
            close_sinks(x, i);
    }
    for (int i = 0; i < MCF_MAX_STREAMS; i++) {
        stream *s = &x->streams[i];
        if (!s->used || (device >= 0 && s->now.set.device != device) || (name && strcmp(s->now.set.name, name) != 0))
            continue;
        found = 1;
        if (!on)
            stop(x, s, MCF_STREAM_OFF, now);
        else if (s->now.state != MCF_STREAM_RUNNING && s->now.state != MCF_STREAM_WAITING)
            start(x, s, now);
    }
    return found ? NULL : name ? "there is no stream or listener of that name" : "there is no traffic to start or stop there";
}

const char *mcf_traffic_remove(mcf_traffic *x, int device, const char *name)
{
    stream *s = find_stream(x, device, name);
    if (s) {
        stop(x, s, MCF_STREAM_OFF, 0);
        s->used = 0;
        set_next(x, s, INT64_MAX);
        return NULL;
    }
    for (int i = 0; i < MCF_MAX_LISTENERS; i++)
        if (x->listeners[i].used && x->listeners[i].now.set.device == device && is_named(&x->listeners[i].now.set, name)) {
            x->listeners[i].used = 0;
            close_sinks(x, i);
            return NULL;
        }
    return "there is no stream or listener of that name";
}

mcf_traffic *mcf_traffic_new(const mcf_topology *t, const mcf_traffic_callbacks *callbacks, int64_t now)
{
    mcf_traffic *x = calloc(1, sizeof *x);
    if (!x)
        return NULL;
    x->t = t;
    x->callbacks = *callbacks;
    for (int i = 0; i < SINKS; i++)
        x->sink_next[i] = INT64_MAX;
    x->soonest = -1;
    for (int i = 0; i < t->listener_count; i++)
        mcf_traffic_add_listener(x, &t->listeners[i]);
    for (int i = 0; i < t->stream_count; i++) {
        mcf_flow s = t->streams[i];
        s.at_start = 0; /* once everything else is ready */
        mcf_traffic_add_stream(x, &s, now);
        x->streams[i].now.set.at_start = t->streams[i].at_start;
        if (t->streams[i].at_start) {
            x->streams[i].now.state = MCF_STREAM_WAITING;
            x->streams[i].iface = iface_of(t, s.device);
            x->streams[i].id = new_id(x, &x->streams[i]);
        }
    }
    return x;
}

void mcf_traffic_free(mcf_traffic *x)
{
    for (int i = 0; x && i < MCF_MAX_STREAMS; i++)
        mcf_tcp_free(x->streams[i].tcp);
    for (int i = 0; x && i < SINKS; i++)
        mcf_tcp_sink_free(x->sinks[i].tcp);
    free(x);
}

/* --- Sending ---------------------------------------------------------------------- */

int64_t mcf_traffic_next(mcf_traffic *x)
{
    if (x->soonest < 0) {
        int64_t next = INT64_MAX;
        x->soonest = 0;
        for (int i = 0; i < x->stream_top; i++)
            if (x->next[i] < next) {
                next = x->next[i];
                x->soonest = i;
            }
        for (int i = 0; i < x->sink_top; i++)
            if (x->sink_next[i] < next) {
                next = x->sink_next[i];
                x->soonest = MCF_MAX_STREAMS + i;
            }
        x->first = next;
    }
    return x->first;
}

int64_t mcf_traffic_time(mcf_traffic *x, int64_t real)
{
    const int64_t due = mcf_traffic_next(x);
    stream *s = x->soonest < MCF_MAX_STREAMS ? &x->streams[x->soonest] : NULL;
    if (!s || s->now.set.type == MCF_FLOW_TCP) /* like any computer, it is just late */
        return real - due > TCP_LATE_NS ? real : due;
    if (real - due <= LATE_NS)
        return due;
    s->skipped += real - due; /* this computer was too slow, or stood still */
    s->base = real;
    s->base_bytes = 0;
    return real;
}

/* The size of its packets now, as frames. */
static size_t frame_size(const mcf_traffic *x, const stream *s)
{
    const mcf_iface *f = &x->t->ifaces[s->iface];
    size_t most = f->link < 0 ? MCF_MTU : mcf_settings_mtu(&x->t->links[f->link].settings), size = s->now.set.size;
    if (s->mtu && s->mtu < most)
        most = s->mtu;
    return MCF_ETH + (size && size < most ? size : most);
}

/* Lets a TCP connection do what it has to, and sees what became of it. */
static void run_tcp(mcf_traffic *x, stream *s, int64_t now)
{
    mcf_flow_status *n = &s->now;
    mcf_segment g;
    if (!s->tcp) { /* the one before was refused or broken off */
        open_tcp(x, s, now);
        if (!s->tcp)
            stop(x, s, MCF_STREAM_DONE, now);
        return;
    }
    const int send = mcf_tcp_run(s->tcp, now, &g);
    const mcf_tcp_state state = mcf_tcp_state_of(s->tcp);
    n->tcp = mcf_tcp_now(s->tcp, now);
    set_next(x, s, mcf_tcp_next(s->tcp));
    if (state == MCF_TCP_OPEN && n->state == MCF_STREAM_WAITING) {
        n->state = MCF_STREAM_RUNNING;
        s->started = s->started ? s->started : now;
    } else if (state >= MCF_TCP_FINISHING && state <= MCF_TCP_FINISHED && n->state == MCF_STREAM_RUNNING) {
        s->ended = now; /* all has arrived, and only the goodbye is left */
        n->state = MCF_STREAM_DONE;
    } else if (state == MCF_TCP_BROKEN) {
        n->state = MCF_STREAM_WAITING;
        s->trouble = n->tcp.rtt_ms > 0 ? "the connection was broken off" : "nothing listens at that port";
        s->trouble_at = now;
        mcf_tcp_free(s->tcp);
        s->tcp = NULL;
        s->tcp_before = s->counts.data;
        set_next(x, s, now + WARM_NS);
    }
    if (send) /* last, because the answer may come at once */
        send_segment(x, s->iface, s->dest, port_of(x, s), n->set.port, &g);
}

static void run_sink(mcf_traffic *x, sink *k)
{
    mcf_segment g;
    const int send = mcf_tcp_sink_run(k->tcp, &g);
    x->sink_next[k - x->sinks] = mcf_tcp_sink_next(k->tcp);
    x->soonest = -1;
    if (send)
        send_segment(x, iface_of(x->t, k->device), k->from, k->port, k->from_port, &g);
}

void mcf_traffic_run(mcf_traffic *x, int64_t at)
{
    if (mcf_traffic_next(x) == INT64_MAX)
        return;
    if (x->soonest >= MCF_MAX_STREAMS) {
        run_sink(x, &x->sinks[x->soonest - MCF_MAX_STREAMS]);
        return;
    }
    stream *s = &x->streams[x->soonest];
    mcf_flow_status *n = &s->now;
    if (n->set.type == MCF_FLOW_TCP) {
        run_tcp(x, s, at);
        return;
    }
    if (n->state == MCF_STREAM_WAITING) { /* the first ping was answered, or had its time */
        n->state = MCF_STREAM_RUNNING;
        s->base = s->started = at;
        s->base_bytes = 0;
    }
    if (n->set.total && n->sent_bytes >= n->set.total) { /* the total was lowered */
        stop(x, s, MCF_STREAM_DONE, at);
        return;
    }
    size_t size = frame_size(x, s);
    if (n->set.total) {
        const uint64_t left = n->set.total - n->sent_bytes;
        if (left < size)
            size = left < MCF_ETH + MCF_LOWEST_SIZE ? MCF_ETH + MCF_LOWEST_SIZE : (size_t)left;
    }
    s->base_bytes += size;
    set_next(x, s, s->base + (int64_t)((double)s->base_bytes * 8e9 / (double)n->set.rate_bps));
    const uint64_t number = n->sent++;
    n->sent_bytes += size;
    if (n->set.total && n->sent_bytes >= n->set.total)
        stop(x, s, MCF_STREAM_DONE, at);
    send_packet(x, s, n->set.type == MCF_FLOW_ICMP, size, number, at); /* last, because the answer may come at once */
}

void mcf_traffic_tick(mcf_traffic *x, int64_t now)
{
    for (int i = 0; i < x->sink_top; i++)
        if (x->sinks[i].tcp && mcf_tcp_sink_done(x->sinks[i].tcp, now))
            free_sink(x, &x->sinks[i]);
    for (int i = 0; i < MCF_MAX_STREAMS; i++) {
        stream *s = &x->streams[i];
        if (!s->used)
            continue;
        s->past[s->past_next] = s->now.sent;
        s->past_at[s->past_next] = now;
        s->past_next = (s->past_next + 1) % PAST;
        /* A VM may have got its address by now, or another one. */
        if (s->now.state == MCF_STREAM_WAITING && !s->dest)
            look_up(x, s, now);
        else if (s->now.state == MCF_STREAM_RUNNING && !s->tcp) {
            uint32_t dest = x->callbacks.find(x->callbacks.context, s->now.set.to);
            if (dest && dest != s->dest && is_inside(x->t, dest))
                s->dest = dest;
        }
    }
}

/* --- Receiving -------------------------------------------------------------------- */

/* Counts a packet of one of the streams at its destination, or a ping that came back. */
static void arrived(mcf_traffic *x, const uint8_t *stamp, int from_ping, int device, size_t n, int64_t now)
{
    if (mcf_get32(stamp) != MAGIC)
        return;
    const uint32_t id = mcf_get32(stamp + 4);
    const uint64_t number = get64(stamp + 8);
    const int64_t since = (int64_t)get64(stamp + 16);
    stream *s = &x->streams[id & 255];
    if (!s->used || s->id != id || (from_ping && s->now.set.device != device))
        return;
    if (from_ping && number == UINT64_MAX) { /* the first ping, so the way is clear */
        if (s->now.state == MCF_STREAM_WAITING && s->dest)
            set_next(x, s, now);
        return;
    }
    if (s->now.set.type != (from_ping ? MCF_FLOW_ICMP : MCF_FLOW_UDP) || number >= s->now.sent)
        return;
    s->now.received++;
    s->now.received_bytes += n;
    if (now > since)
        s->now.delay_us += (uint64_t)(now - since) / 1000;
    if (number >= s->expected) {
        s->gaps += number - s->expected;
        s->expected = number + 1;
    }
}

/* A TCP segment, for a stream or for a listener. */
static int hear_tcp(mcf_traffic *x, int device, const uint8_t *p, size_t n, size_t l4, int64_t now)
{
    const uint8_t *tcp = p + l4;
    const uint32_t from = mcf_get32(p + 26), to = mcf_get32(p + 30);
    const unsigned from_port = mcf_get16(tcp), port = mcf_get16(tcp + 2);
    const size_t header = n >= l4 + MCF_TCP_HEADER ? (size_t)(tcp[12] >> 4) * 4 : 0;
    if (header < MCF_TCP_HEADER || l4 + header > n)
        return 0;
    const size_t data = n - l4 - header;
    for (int i = 0; i < x->stream_top; i++) {
        stream *s = &x->streams[i];
        if (!s->used || !s->tcp || s->now.set.device != device || s->dest != from || s->now.set.port != from_port || port_of(x, s) != port)
            continue;
        mcf_tcp_hear(s->tcp, tcp, header, data, now);
        /* Never answered from here, or two of them could call each other without end. */
        set_next(x, s, mcf_tcp_state_of(s->tcp) == MCF_TCP_BROKEN || (mcf_tcp_state_of(s->tcp) == MCF_TCP_OPEN && s->now.state == MCF_STREAM_WAITING) ?
                           now : later(mcf_tcp_next(s->tcp), now));
        return 1;
    }
    sink *k = NULL;
    for (int i = 0; i < x->sink_top && !k; i++)
        if (x->sinks[i].tcp && x->sinks[i].device == device && x->sinks[i].port == port && x->sinks[i].from_port == from_port && x->sinks[i].from == from)
            k = &x->sinks[i];
    int listener = k ? k->listener : -1;
    for (int i = 0; i < x->listener_top && !k && tcp[13] & MCF_SYN && !(tcp[13] & MCF_ACK); i++) {
        const mcf_listener_status *l = &x->listeners[i].now;
        if (x->listeners[i].used && l->on && l->set.tcp && l->set.device == device && l->set.port == port)
            listener = i;
    }
    if (listener < 0)
        return tcp[13] & MCF_RST ? 1 : 0; /* an answer to that would be too much */
    for (int i = 0; i < SINKS && !k; i++)
        if (!x->sinks[i].tcp) {
            k = &x->sinks[i];
            const mcf_iface *f = &x->t->ifaces[iface_of(x->t, device)];
            const unsigned mtu = f->link < 0 ? MCF_MTU : mcf_settings_mtu(&x->t->links[f->link].settings);
            *k = (sink){mcf_tcp_sink_new(mtu - MCF_IP_HEADER - MCF_TCP_HEADER, ++x->next_id * 2654435761u), device, listener, from, to, from_port, port};
            if (i >= x->sink_top)
                x->sink_top = i + 1;
        }
    if (!k || !k->tcp)
        return 1; /* there are too many */
    mcf_listener_status *l = &x->listeners[listener].now;
    l->packets++;
    l->bytes += n;
    l->from = from;
    mcf_segment g;
    const int send = mcf_tcp_sink_hear(k->tcp, tcp, header, data, now, &g);
    x->sink_next[k - x->sinks] = mcf_tcp_sink_next(k->tcp);
    x->soonest = -1;
    if (send)
        send_segment(x, iface_of(x->t, device), from, port, from_port, &g);
    return 1;
}

int mcf_traffic_hear(mcf_traffic *x, int device, const uint8_t *p, size_t n, size_t l4, int64_t now)
{
    if (n < l4 + 8)
        return 0;
    const int stamped = n >= l4 + 8 + STAMP;
    if (p[23] == MCF_ICMP) {
        const unsigned id = mcf_get16(p + l4 + 4);
        if (p[l4] != 0 || id < PING_ID || id >= PING_ID + MCF_MAX_STREAMS)
            return 0;
        if (stamped)
            arrived(x, p + l4 + 8, 1, device, n, now);
        return 1;
    }
    if (p[23] == MCF_TCP)
        return hear_tcp(x, device, p, n, l4, now);
    if (p[23] != MCF_UDP)
        return 0;
    for (int i = 0; i < x->listener_top; i++) {
        mcf_listener_status *l = &x->listeners[i].now;
        if (!x->listeners[i].used || !l->on || l->set.tcp || l->set.device != device || l->set.port != mcf_get16(p + l4 + 2))
            continue;
        l->packets++;
        l->bytes += n;
        l->from = mcf_get32(p + 26);
        if (stamped)
            arrived(x, p + l4 + 8, 0, device, n, now);
        return 1;
    }
    return 0;
}

void mcf_traffic_hear_error(mcf_traffic *x, int device, int type, int code, unsigned mtu, const uint8_t *q, int64_t now)
{
    const uint8_t *l4 = q + (size_t)(q[0] & 15) * 4;
    for (int i = 0; i < MCF_MAX_STREAMS; i++) {
        stream *s = &x->streams[i];
        if (!s->used || s->now.set.device != device || !s->dest || mcf_get32(q + 16) != s->dest)
            continue;
        if (q[9] == MCF_ICMP ? mcf_get16(l4 + 4) != (unsigned)(PING_ID + i) :
            s->now.set.type == MCF_FLOW_ICMP || q[9] != (s->now.set.type == MCF_FLOW_TCP ? MCF_TCP : MCF_UDP) || mcf_get16(l4) != port_of(x, s) || mcf_get16(l4 + 2) != s->now.set.port)
            continue;
        if (type == 3 && code == 4) {
            if (mtu >= 68 && (!s->mtu || mtu < s->mtu))
                s->mtu = mtu; /* the next ones are smaller */
            if (s->tcp) {
                mcf_tcp_shrink(s->tcp, (unsigned)frame_size(x, s) - MCF_ETH - MCF_IP_HEADER - MCF_TCP_HEADER);
                set_next(x, s, now);
            }
            continue;
        }
        s->trouble_at = now;
        s->trouble = type == 11 ? "there are too many routers on the way" :
                     code == 3 ? "nothing listens at that port" :
                     code == 1 ? "nobody has that address" : "the destination cannot be reached";
        if (s->tcp && type == 3 && code == 3 && s->now.state != MCF_STREAM_DONE) { /* refused: try again later */
            mcf_tcp_free(s->tcp);
            s->tcp = NULL;
            s->tcp_before = s->counts.data;
            s->now.state = MCF_STREAM_WAITING;
            set_next(x, s, now + WARM_NS);
        }
    }
}

/* --- Results ------------------------------------------------------------------------ */

int mcf_traffic_stream(const mcf_traffic *x, int i, int64_t now, mcf_flow_status *out)
{
    const stream *s = NULL;
    for (int k = 0; k < MCF_MAX_STREAMS && !s; k++)
        if (x->streams[k].used && !i--)
            s = &x->streams[k];
    if (!s)
        return 0;
    *out = s->now;
    const int64_t end = s->now.state == MCF_STREAM_RUNNING ? now : s->ended;
    out->elapsed_ms = s->started && end > s->started ? (end - s->started) / 1000000 : 0;
    /* Lost are those that later ones have overtaken, and those that are long overdue. */
    uint64_t due = 0;
    for (int k = 0; k < PAST; k++)
        if (s->past_at[k] && now - s->past_at[k] >= 2500000000 && s->past[k] <= s->now.sent && s->past[k] > due)
            due = s->past[k];
    out->lost = s->gaps;
    if (due > s->now.received && due - s->now.received > out->lost)
        out->lost = due - s->now.received;
    out->phase = s->tcp ? mcf_tcp_phase(s->tcp) : "";
    if (s->now.set.type == MCF_FLOW_TCP) {
        const mcf_tcp_counts *c = &s->counts;
        out->sent = c->sent;
        out->sent_bytes = c->sent_bytes;
        out->received = c->arrived;
        out->received_bytes = c->arrived_bytes;
        out->lost = c->resent;
        out->delay_us = c->delay_us;
        out->timeouts = c->timeouts;
    }
    if (s->trouble && now - s->trouble_at < NOTE_NS)
        out->note = s->trouble;
    else if (s->now.state == MCF_STREAM_RUNNING && s->skipped > (now - s->started) / 20)
        out->note = "this computer is too slow for this rate";
    return 1;
}

int mcf_traffic_moments(mcf_traffic *x, int device, const char *name, int64_t since, mcf_tcp_moment *out, int most)
{
    const stream *s = find_stream(x, device, name);
    return !s || s->now.set.type != MCF_FLOW_TCP ? -1 : s->tcp ? mcf_tcp_past(s->tcp, since, out, most) : 0;
}

int mcf_traffic_listener(const mcf_traffic *x, int i, mcf_listener_status *out)
{
    for (int k = 0; k < MCF_MAX_LISTENERS; k++)
        if (x->listeners[k].used && !i--) {
            *out = x->listeners[k].now;
            return 1;
        }
    return 0;
}
