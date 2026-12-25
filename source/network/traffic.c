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
    PAST = 16 /* ticks */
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
} stream;

_Static_assert(MCF_MAX_STREAMS <= 256, "the last byte of an id is enough");

struct mcf_traffic {
    const mcf_topology *t;
    mcf_traffic_callbacks callbacks;
    stream streams[MCF_MAX_STREAMS];
    struct { int used; mcf_listener_status now; } listeners[MCF_MAX_LISTENERS];
    int64_t next[MCF_MAX_STREAMS]; /* when each stream sends, apart so that they are quick to look through */
    int soonest;                   /* the first of them, or -1 if that has to be looked up */
    int stream_top, listener_top;  /* no slot from here on is used */
    uint32_t next_id;
    uint8_t packet[MCF_ETH_MAX];
};

static void put64(uint8_t *p, uint64_t v)
{
    mcf_put32(p, (uint32_t)(v >> 32));
    mcf_put32(p + 4, (uint32_t)v);
}
static uint64_t get64(const uint8_t *p) { return (uint64_t)mcf_get32(p) << 32 | mcf_get32(p + 4); }

static void set_next(mcf_traffic *x, const stream *s, int64_t next)
{
    x->next[s - x->streams] = next;
    x->soonest = -1;
}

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
    return s->now.set.from_port ? s->now.set.from_port : FIRST_PORT + (unsigned)(s - x->streams);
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
    n->known = n->set.icmp || (device >= 0 && x->t->devices[device].type == MCF_TRAFFIC);
    n->note = "";
    n->state = MCF_STREAM_WAITING;
    s->dest = dest;
    set_next(x, s, now + WARM_NS);
    send_packet(x, s, 1, MCF_ETH + 64, UINT64_MAX, now);
}

/* The last byte says which stream it is. */
static uint32_t new_id(mcf_traffic *x, const stream *s) { return ++x->next_id << 8 | (uint32_t)(s - x->streams); }

static void start(mcf_traffic *x, stream *s, int64_t now)
{
    mcf_flow set = s->now.set;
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
    snprintf(own, sizeof own, "udp/%u", l->port);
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
    if (on && (was.icmp != set->icmp || was.port != set->port || was.from_port != set->from_port || strcmp(was.to, set->to) != 0)) {
        start(x, s, now);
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
        if (x->listeners[i].used && x->listeners[i].now.set.device == set->device && x->listeners[i].now.set.port == set->port) {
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
        s->used = 0;
        set_next(x, s, INT64_MAX);
        return NULL;
    }
    for (int i = 0; i < MCF_MAX_LISTENERS; i++)
        if (x->listeners[i].used && x->listeners[i].now.set.device == device && is_named(&x->listeners[i].now.set, name)) {
            x->listeners[i].used = 0;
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

void mcf_traffic_free(mcf_traffic *x) { free(x); }

/* --- Sending ---------------------------------------------------------------------- */

int64_t mcf_traffic_next(mcf_traffic *x)
{
    if (!x->stream_top)
        return INT64_MAX;
    if (x->soonest < 0) {
        x->soonest = 0;
        for (int i = 1; i < x->stream_top; i++)
            if (x->next[i] < x->next[x->soonest])
                x->soonest = i;
    }
    return x->next[x->soonest];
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

void mcf_traffic_run(mcf_traffic *x, int64_t real)
{
    int64_t at = mcf_traffic_next(x);
    if (at == INT64_MAX)
        return;
    stream *s = &x->streams[x->soonest];
    mcf_flow_status *n = &s->now;
    if (n->state == MCF_STREAM_WAITING) { /* the first ping was answered, or had its time */
        n->state = MCF_STREAM_RUNNING;
        s->base = s->started = at;
        s->base_bytes = 0;
    }
    if (n->set.total && n->sent_bytes >= n->set.total) { /* the total was lowered */
        stop(x, s, MCF_STREAM_DONE, at);
        return;
    }
    if (real - at > LATE_NS) { /* this computer was too slow, or stood still */
        s->skipped += real - at;
        s->base = at = real;
        s->base_bytes = 0;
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
    send_packet(x, s, n->set.icmp, size, number, at); /* last, because the answer may come at once */
}

void mcf_traffic_tick(mcf_traffic *x, int64_t now)
{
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
        else if (s->now.state == MCF_STREAM_RUNNING) {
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
    if (s->now.set.icmp != from_ping || number >= s->now.sent)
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
    if (p[23] != MCF_UDP)
        return 0;
    for (int i = 0; i < x->listener_top; i++) {
        mcf_listener_status *l = &x->listeners[i].now;
        if (!x->listeners[i].used || !l->on || l->set.device != device || l->set.port != mcf_get16(p + l4 + 2))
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
            q[9] != MCF_UDP || s->now.set.icmp || mcf_get16(l4) != port_of(x, s) || mcf_get16(l4 + 2) != s->now.set.port)
            continue;
        if (type == 3 && code == 4) {
            if (mtu >= 68 && (!s->mtu || mtu < s->mtu))
                s->mtu = mtu; /* the next ones are smaller */
            continue;
        }
        s->trouble_at = now;
        s->trouble = type == 11 ? "there are too many routers on the way" :
                     code == 3 ? "nothing listens at that port" :
                     code == 1 ? "nobody has that address" : "the destination cannot be reached";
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
    if (s->trouble && now - s->trouble_at < NOTE_NS)
        out->note = s->trouble;
    else if (s->now.state == MCF_STREAM_RUNNING && s->skipped > (now - s->started) / 20)
        out->note = "this computer is too slow for this rate";
    return 1;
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
