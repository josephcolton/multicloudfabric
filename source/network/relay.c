/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/relay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "network/ipv6.h"
#include "network/packet.h"

enum { SETS = 512, WAYS = 8, FIRST_PORT = 20000 /* and then one for each connection */ };
#define UDP_IDLE 60000000000LL
#define TCP_IDLE 600000000000LL
#define RECENT 10000000000LL

typedef struct {
    int used;
    mcf_forward_status now;
    mcf_ip6 to[2]; /* by IPv4 and by IPv6, or :: while it is not known */
} rule;

/* A client's port, which has a port of the test host to itself. */
typedef struct {
    int rule; /* plus one, or 0 if it is free */
    mcf_ip6 client, self;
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
    int known = 0, inside = 0;
    for (int six = 0; six < 2; six++) {
        mcf_ip6 to;
        uint32_t four = 0;
        int near = 0;
        x->to[six] = (mcf_ip6){{0}};
        if (!r->find(r->context, x->now.set.to, six, &to))
            continue;
        known = 1;
        mcf_ip6_is_ip(&to, &four);
        for (int i = 0; i < t->iface_count; i++) {
            const mcf_iface *f = &t->ifaces[i];
            near |= six ? f->bits6 && mcf_ip6_near(&f->address6, &to, f->bits6) : f->address && !((f->address ^ four) & f->mask);
        }
        if (near)
            x->to[six] = to;
        inside |= near;
    }
    x->now.note = inside ? "" : known ? "the destination is not in this network" : "the address of the destination is not known yet";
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
static connection *connect_client(mcf_relay *r, int rule_number, const mcf_ip6 *client, unsigned port, const mcf_ip6 *self, int64_t now)
{
    const uint32_t bits = mcf_get32(client->b) ^ mcf_get32(client->b + 4) * 31u ^ mcf_get32(client->b + 8) * 961u ^ mcf_get32(client->b + 12);
    connection *set = &r->connections[(bits * 2654435761u ^ port * 40503u ^ (uint32_t)rule_number * 977u) % SETS * WAYS], *slot = set;
    for (int i = 0; i < WAYS; i++) {
        if (set[i].rule == rule_number && set[i].port == port && mcf_ip6_same(&set[i].client, client) && mcf_ip6_same(&set[i].self, self))
            return &set[i];
        if (!set[i].rule || (slot->rule && set[i].seen < slot->seen))
            slot = slot->rule ? &set[i] : slot;
    }
    *slot = (connection){rule_number, *client, *self, port, now};
    return slot;
}

/* The connection that has this port of a test host, or NULL. */
static connection *own_connection(mcf_relay *r, int device, int protocol, const mcf_ip6 *self, unsigned port, int64_t now)
{
    if (port < FIRST_PORT || port >= FIRST_PORT + SETS * WAYS)
        return NULL;
    connection *c = &r->connections[port - FIRST_PORT];
    if (!c->rule || !mcf_ip6_same(&c->self, self))
        return NULL;
    const mcf_forward *set = &r->rules[c->rule - 1].now.set;
    if (set->device != device || protocol != (set->tcp ? MCF_TCP : MCF_UDP) || now - c->seen > (set->tcp ? TCP_IDLE : UDP_IDLE))
        return NULL;
    return c;
}

/* The addresses in an IP packet, without its Ethernet header. Those of IPv4 have 4 bytes each, and those of IPv6 have 16. */
static int is_six(const uint8_t *ip) { return ip[0] >> 4 == 6; }
static mcf_ip6 source_of(const uint8_t *ip) { return is_six(ip) ? mcf_ip6_at(ip + 8) : mcf_ip6_from_ip(mcf_get32(ip + 12)); }
static mcf_ip6 dest_of(const uint8_t *ip) { return is_six(ip) ? mcf_ip6_at(ip + 24) : mcf_ip6_from_ip(mcf_get32(ip + 16)); }
static int protocol_of(const uint8_t *ip) { return ip[is_six(ip) ? 6 : 9]; }

static void set_addresses(uint8_t *ip, const mcf_ip6 *from, const mcf_ip6 *to)
{
    uint32_t a = 0, b = 0;
    if (is_six(ip)) {
        memcpy(ip + 8, from->b, 16);
        memcpy(ip + 24, to->b, 16);
        return;
    }
    mcf_ip6_is_ip(from, &a);
    mcf_ip6_is_ip(to, &b);
    mcf_put32(ip + 12, a);
    mcf_put32(ip + 16, b);
    mcf_put16(ip + 10, 0);
    mcf_put16(ip + 10, mcf_checksum(mcf_sum(0, ip, (size_t)(ip[0] & 15) * 4)));
}

/* Writes other addresses and ports into a packet, and corrects its checksums. With
 * 'part', it is only the beginning of one, whose TCP or UDP checksum may be missing. */
static void readdress(uint8_t *ip, uint8_t *l4, size_t part, const mcf_ip6 *from, unsigned from_port, const mcf_ip6 *to, unsigned to_port)
{
    const uint8_t *addresses = ip + (is_six(ip) ? 8 : 12);
    const size_t size = is_six(ip) ? 32 : 8;
    uint8_t *check = protocol_of(ip) == MCF_TCP ? (part >= 18 ? l4 + 16 : NULL) : (part >= 8 && mcf_get16(l4 + 6) ? l4 + 6 : NULL);
    uint32_t before = mcf_sum(mcf_sum(0, addresses, size), l4, 4);
    set_addresses(ip, from, to);
    mcf_put16(l4, from_port);
    mcf_put16(l4 + 2, to_port);
    if (check) {
        while (before >> 16)
            before = (before & 0xFFFF) + (before >> 16);
        uint32_t sum = (uint16_t)~mcf_get16(check) + (uint32_t)(uint16_t)~before;
        const uint16_t value = mcf_checksum(mcf_sum(mcf_sum(sum, addresses, size), l4, 4));
        mcf_put16(check, protocol_of(ip) == MCF_UDP && !value ? 0xFFFF : value);
    }
}

/* An ICMP error about something that was passed on is for whoever sent that: without
 * it, TCP would not find out that its packets are too big. */
static int take_error(mcf_relay *r, int device, uint8_t *p, size_t n, size_t l4, int64_t now)
{
    const int six = is_six(p + MCF_ETH);
    const size_t least = six ? MCF_IP6_HEADER : MCF_IP_HEADER;
    if (n < l4 + 8 + least || (six ? p[l4] < MCF_IP6_UNREACHABLE || p[l4] > MCF_IP6_EXPIRED : p[l4] != 3 && p[l4] != 11))
        return 0;
    uint8_t *q = p + l4 + 8;
    const size_t header = six ? least : (size_t)(q[0] & 15) * 4;
    if (is_six(q) != six || header < least || n < l4 + 8 + header + 8 || (protocol_of(q) != MCF_TCP && protocol_of(q) != MCF_UDP))
        return 0;
    uint8_t *ports = q + header;
    const size_t part = n - (l4 + 8 + header);
    const mcf_ip6 self = source_of(q), other = dest_of(q);
    /* Either a packet on its way to the destination, or an answer to the client. */
    connection *c = own_connection(r, device, protocol_of(q), &self, mcf_get16(ports), now);
    mcf_ip6 to;
    if (c) {
        to = c->client;
        readdress(q, ports, part, &to, c->port, &self, r->rules[c->rule - 1].now.set.port);
    } else {
        for (int i = 0; i < SETS * WAYS && !c; i++) {
            connection *x = &r->connections[i];
            if (x->rule && x->port == mcf_get16(ports + 2) && mcf_ip6_same(&x->self, &self) && mcf_ip6_same(&x->client, &other) &&
                r->rules[x->rule - 1].now.set.device == device && r->rules[x->rule - 1].now.set.port == mcf_get16(ports) &&
                protocol_of(q) == (r->rules[x->rule - 1].now.set.tcp ? MCF_TCP : MCF_UDP))
                c = x;
        }
        if (!c || mcf_ip6_is_none(&r->rules[c->rule - 1].to[six]))
            return 0;
        to = r->rules[c->rule - 1].to[six];
        readdress(q, ports, part, &to, r->rules[c->rule - 1].now.set.to_port, &self, FIRST_PORT + (unsigned)(c - r->connections));
    }
    if (!r->rules[c->rule - 1].now.on)
        return 0;
    set_addresses(p + MCF_ETH, &self, &to);
    if (six) {
        mcf_icmp6_sign(p, n);
    } else {
        mcf_put16(p + l4 + 2, 0);
        mcf_put16(p + l4 + 2, mcf_checksum(mcf_sum(0, p + l4, n - l4)));
    }
    return 1;
}

int mcf_relay_take(mcf_relay *r, int device, uint8_t *p, size_t n, size_t l4, int64_t now)
{
    uint8_t *ip = p + MCF_ETH;
    const int six = is_six(ip), protocol = protocol_of(ip);
    if (!r->top || (!six && mcf_get16(ip + 6) & 0x3FFF)) /* a piece has no ports */
        return 0;
    if (protocol == (six ? MCF_ICMP6 : MCF_ICMP))
        return take_error(r, device, p, n, l4, now);
    if ((protocol != MCF_TCP && protocol != MCF_UDP) || n < l4 + 8)
        return 0;
    const mcf_ip6 from = source_of(ip), self = dest_of(ip);
    const unsigned from_port = mcf_get16(p + l4), port = mcf_get16(p + l4 + 2);
    rule *x = NULL;
    connection *c = own_connection(r, device, protocol, &self, port, now);
    if (c) { /* an answer */
        x = &r->rules[c->rule - 1];
        if (!mcf_ip6_same(&from, &x->to[six]) || from_port != x->now.set.to_port || !x->now.on)
            return 0;
        readdress(ip, p + l4, n - l4, &self, x->now.set.port, &c->client, c->port);
    } else {
        for (int i = 0; i < r->top && !x; i++)
            if (r->rules[i].used && r->rules[i].now.on && r->rules[i].now.set.device == device && r->rules[i].now.set.port == port &&
                protocol == (r->rules[i].now.set.tcp ? MCF_TCP : MCF_UDP))
                x = &r->rules[i];
        if (!x || mcf_ip6_is_none(&x->to[six]))
            return 0;
        c = connect_client(r, (int)(x - r->rules) + 1, &from, from_port, &self, now);
        readdress(ip, p + l4, n - l4, &self, FIRST_PORT + (unsigned)(c - r->connections), &x->to[six], x->now.set.to_port);
    }
    c->seen = now;
    x->now.packets++;
    x->now.bytes += n;
    return 1;
}
