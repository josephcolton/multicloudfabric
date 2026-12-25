/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/relay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "network/packet.h"

enum { SETS = 512, WAYS = 8, FIRST_PORT = 20000 /* and then one for each connection */ };
#define UDP_IDLE 60000000000LL
#define TCP_IDLE 600000000000LL
#define RECENT 10000000000LL

typedef struct {
    int used;
    mcf_forward_status now;
    uint32_t to; /* or 0 while it is not known */
} rule;

/* A client's port, which has a port of the test host to itself. */
typedef struct {
    int rule; /* plus one, or 0 if it is free */
    uint32_t client, self;
    unsigned port;
    int64_t seen;
} connection;

struct mcf_relay {
    const mcf_topology *t;
    mcf_relay_find find;
    void *context;
    rule rules[MCF_MAX_FORWARDS];
    int top; /* no rule from here on is used */
    connection connections[SETS * WAYS];
};

static int is_named(const rule *x, int device, const char *name)
{
    char own[16];
    snprintf(own, sizeof own, "%s/%u", x->now.set.tcp ? "tcp" : "udp", x->now.set.port);
    return x->used && x->now.set.device == device && !strcmp(own, name);
}

static rule *find_rule(mcf_relay *r, int device, const char *name)
{
    for (int i = 0; i < r->top; i++)
        if (is_named(&r->rules[i], device, name))
            return &r->rules[i];
    return NULL;
}

int mcf_relay_has(const mcf_relay *r, int device, const char *name)
{
    for (int i = 0; i < r->top; i++)
        if (is_named(&r->rules[i], device, name))
            return 1;
    return 0;
}

/* Nothing is passed on out of the network. */
static void look_up(mcf_relay *r, rule *x)
{
    const mcf_topology *t = r->t;
    x->to = r->find(r->context, x->now.set.to);
    x->now.note = x->to ? "" : "the address of the destination is not known yet";
    int inside = 0;
    for (int i = 0; x->to && i < t->iface_count; i++)
        inside |= t->ifaces[i].address && !((t->ifaces[i].address ^ x->to) & t->ifaces[i].mask);
    if (x->to && !inside) {
        x->to = 0;
        x->now.note = "the destination is not in this network";
    }
}

static void forget(mcf_relay *r, const rule *x)
{
    for (int i = 0; i < SETS * WAYS; i++)
        if (r->connections[i].rule == (int)(x - r->rules) + 1)
            r->connections[i].rule = 0;
}

const char *mcf_relay_add(mcf_relay *r, const mcf_forward *set)
{
    char name[16];
    snprintf(name, sizeof name, "%s/%u", set->tcp ? "tcp" : "udp", set->port);
    rule *x = find_rule(r, set->device, name);
    for (int i = 0; i < MCF_MAX_FORWARDS && !x; i++)
        if (!r->rules[i].used) {
            x = &r->rules[i];
            memset(x, 0, sizeof *x);
            x->now.on = 1;
            if (i >= r->top)
                r->top = i + 1;
        }
    if (!x)
        return "there are too many forwarded ports";
    forget(r, x);
    x->used = 1;
    x->now.set = *set;
    look_up(r, x);
    return NULL;
}

const char *mcf_relay_switch(mcf_relay *r, int device, const char *name, int on)
{
    rule *x = find_rule(r, device, name);
    if (!x)
        return "there is no forwarded port of that name";
    if (on && !x->now.on)
        x->now.packets = x->now.bytes = 0;
    x->now.on = on;
    return NULL;
}

const char *mcf_relay_remove(mcf_relay *r, int device, const char *name)
{
    rule *x = find_rule(r, device, name);
    if (!x)
        return "there is no forwarded port of that name";
    forget(r, x);
    x->used = 0;
    return NULL;
}

int mcf_relay_rule(const mcf_relay *r, int i, int64_t now, mcf_forward_status *out)
{
    for (int k = 0; k < r->top; k++)
        if (r->rules[k].used && !i--) {
            *out = r->rules[k].now;
            out->connections = 0;
            for (int c = 0; c < SETS * WAYS; c++)
                out->connections += r->connections[c].rule == k + 1 && now - r->connections[c].seen < RECENT;
            return 1;
        }
    return 0;
}

mcf_relay *mcf_relay_new(const mcf_topology *t, mcf_relay_find find, void *context)
{
    mcf_relay *r = calloc(1, sizeof *r);
    if (!r)
        return NULL;
    r->t = t;
    r->find = find;
    r->context = context;
    for (int i = 0; i < t->forward_count; i++)
        mcf_relay_add(r, &t->forwards[i]);
    return r;
}

void mcf_relay_free(mcf_relay *r) { free(r); }

void mcf_relay_tick(mcf_relay *r, int64_t now)
{
    (void)now;
    for (int i = 0; i < r->top; i++)
        if (r->rules[i].used)
            look_up(r, &r->rules[i]); /* a VM may have got its address, or another one */
}

/* --- Packets ------------------------------------------------------------------------- */

/* The connection of a client's port, or a new one in place of the oldest. */
static connection *connect_client(mcf_relay *r, int rule_number, uint32_t client, unsigned port, uint32_t self, int64_t now)
{
    connection *set = &r->connections[(client * 2654435761u ^ port * 40503u ^ (uint32_t)rule_number * 977u) % SETS * WAYS], *slot = set;
    for (int i = 0; i < WAYS; i++) {
        if (set[i].rule == rule_number && set[i].client == client && set[i].port == port && set[i].self == self)
            return &set[i];
        if (!set[i].rule || (slot->rule && set[i].seen < slot->seen))
            slot = slot->rule ? &set[i] : slot;
    }
    *slot = (connection){rule_number, client, self, port, now};
    return slot;
}

/* The connection that has this port of a test host, or NULL. */
static connection *own_connection(mcf_relay *r, int device, int protocol, uint32_t self, unsigned port, int64_t now)
{
    if (port < FIRST_PORT || port >= FIRST_PORT + SETS * WAYS)
        return NULL;
    connection *c = &r->connections[port - FIRST_PORT];
    if (!c->rule || c->self != self)
        return NULL;
    const mcf_forward *set = &r->rules[c->rule - 1].now.set;
    if (set->device != device || protocol != (set->tcp ? MCF_TCP : MCF_UDP) || now - c->seen > (set->tcp ? TCP_IDLE : UDP_IDLE))
        return NULL;
    return c;
}

/* Writes other addresses and ports into a packet, and corrects its checksums. With
 * 'part', it is only the beginning of one, whose TCP or UDP checksum may be missing. */
static void readdress(uint8_t *ip, uint8_t *l4, size_t part, uint32_t from, unsigned from_port, uint32_t to, unsigned to_port)
{
    uint8_t *check = ip[9] == MCF_TCP ? (part >= 18 ? l4 + 16 : NULL) : (part >= 8 && mcf_get16(l4 + 6) ? l4 + 6 : NULL);
    uint32_t before = mcf_sum(0, ip + 12, 8) + mcf_sum(0, l4, 4);
    mcf_put32(ip + 12, from);
    mcf_put32(ip + 16, to);
    mcf_put16(l4, from_port);
    mcf_put16(l4 + 2, to_port);
    if (check) {
        while (before >> 16)
            before = (before & 0xFFFF) + (before >> 16);
        uint32_t sum = (uint16_t)~mcf_get16(check) + (uint32_t)(uint16_t)~before;
        const uint16_t value = mcf_checksum(mcf_sum(mcf_sum(sum, ip + 12, 8), l4, 4));
        mcf_put16(check, ip[9] == MCF_UDP && !value ? 0xFFFF : value);
    }
    mcf_put16(ip + 10, 0);
    mcf_put16(ip + 10, mcf_checksum(mcf_sum(0, ip, (size_t)(ip[0] & 15) * 4)));
}

/* An ICMP error about something that was passed on is for whoever sent that: without
 * it, TCP would not find out that its packets are too big. */
static int take_error(mcf_relay *r, int device, uint8_t *p, size_t n, size_t l4, int64_t now)
{
    if (n < l4 + 8 + MCF_IP_HEADER || (p[l4] != 3 && p[l4] != 11))
        return 0;
    uint8_t *q = p + l4 + 8;
    const size_t header = (size_t)(q[0] & 15) * 4;
    if (header < MCF_IP_HEADER || n < l4 + 8 + header + 8 || (q[9] != MCF_TCP && q[9] != MCF_UDP))
        return 0;
    uint8_t *ports = q + header;
    const size_t part = n - (l4 + 8 + header);
    const uint32_t self = mcf_get32(q + 12), other = mcf_get32(q + 16);
    /* Either a packet on its way to the destination, or an answer to the client. */
    connection *c = own_connection(r, device, q[9], self, mcf_get16(ports), now);
    uint32_t to;
    if (c) {
        to = c->client;
        readdress(q, ports, part, c->client, c->port, self, r->rules[c->rule - 1].now.set.port);
    } else {
        for (int i = 0; i < SETS * WAYS && !c; i++) {
            connection *x = &r->connections[i];
            if (x->rule && x->self == self && x->client == other && x->port == mcf_get16(ports + 2) &&
                r->rules[x->rule - 1].now.set.device == device && r->rules[x->rule - 1].now.set.port == mcf_get16(ports) &&
                q[9] == (r->rules[x->rule - 1].now.set.tcp ? MCF_TCP : MCF_UDP))
                c = x;
        }
        if (!c || !r->rules[c->rule - 1].to)
            return 0;
        to = r->rules[c->rule - 1].to;
        readdress(q, ports, part, to, r->rules[c->rule - 1].now.set.to_port, self, FIRST_PORT + (unsigned)(c - r->connections));
    }
    if (!r->rules[c->rule - 1].now.on)
        return 0;
    mcf_put32(p + 26, self);
    mcf_put32(p + 30, to);
    mcf_put16(p + 24, 0);
    mcf_put16(p + 24, mcf_checksum(mcf_sum(0, p + MCF_ETH, l4 - MCF_ETH)));
    mcf_put16(p + l4 + 2, 0);
    mcf_put16(p + l4 + 2, mcf_checksum(mcf_sum(0, p + l4, n - l4)));
    return 1;
}

int mcf_relay_take(mcf_relay *r, int device, uint8_t *p, size_t n, size_t l4, int64_t now)
{
    if (!r->top || mcf_get16(p + 20) & 0x3FFF) /* a piece has no ports */
        return 0;
    if (p[23] == MCF_ICMP)
        return take_error(r, device, p, n, l4, now);
    if ((p[23] != MCF_TCP && p[23] != MCF_UDP) || n < l4 + 8)
        return 0;
    const uint32_t from = mcf_get32(p + 26), self = mcf_get32(p + 30);
    const unsigned from_port = mcf_get16(p + l4), port = mcf_get16(p + l4 + 2);
    rule *x = NULL;
    connection *c = own_connection(r, device, p[23], self, port, now);
    if (c) { /* an answer */
        x = &r->rules[c->rule - 1];
        if (from != x->to || from_port != x->now.set.to_port || !x->now.on)
            return 0;
        readdress(p + MCF_ETH, p + l4, n - l4, self, x->now.set.port, c->client, c->port);
    } else {
        for (int i = 0; i < r->top && !x; i++)
            if (r->rules[i].used && r->rules[i].now.on && r->rules[i].now.set.device == device && r->rules[i].now.set.port == port &&
                p[23] == (r->rules[i].now.set.tcp ? MCF_TCP : MCF_UDP))
                x = &r->rules[i];
        if (!x || !x->to)
            return 0;
        c = connect_client(r, (int)(x - r->rules) + 1, from, from_port, self, now);
        readdress(p + MCF_ETH, p + l4, n - l4, self, FIRST_PORT + (unsigned)(c - r->connections), x->to, x->now.set.to_port);
    }
    c->seen = now;
    x->now.packets++;
    x->now.bytes += n;
    return 1;
}
