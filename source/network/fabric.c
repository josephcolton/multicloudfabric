/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/fabric.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "network/dhcp.h"
#include "network/ipv6.h"
#include "network/packet.h"
#include "network/routing.h"

enum {
    MAC_SETS = 256, MAC_WAYS = 4, MAC_AGE_MS = 300000,
    NEIGHBORS = 256, WAITING = 8, NEIGHBOR_AGE_MS = 60000, ARP_RETRY_MS = 1000, ARP_TRIES = 3,
    ERRORS_PER_SECOND = 100, DNS_CLIENTS = 256, PROBE_DATA = 56, PROBE_ID = 0x4D43,
    PROBE_PORTS = 49152, SYN = 2, RST = 4, ACK = 16,
    ASSEMBLIES = 4, ASSEMBLY_MS = 30000, ANNOUNCE_MS = 60000
};

typedef struct { uint8_t mac[6]; int port, vlan; int64_t seen; } mac_entry;
typedef struct { mac_entry entries[MAC_SETS][MAC_WAYS]; } switch_state;
_Static_assert(MAC_SETS * MAC_WAYS <= (int)MCF_MAX_LEARNED && NEIGHBORS <= (int)MCF_MAX_LEARNED,
               "a full table fits");

/* An address on one of a router's networks, and packets waiting for its MAC. */
typedef struct {
    int used, known, iface, tries, waiting;
    mcf_ip6 ip; /* or an IPv4 address, as mcf_ip6_from_ip makes it */
    uint8_t mac[6];
    int64_t time; /* last confirmed, or last asked */
    size_t lengths[WAITING];
    uint8_t *packets[WAITING];
} neighbor;

typedef struct {
    neighbor neighbors[NEIGHBORS];
    int errors;
    int64_t error_second;
} router_state;

typedef struct { uint32_t ip; int port, iface; } dns_client;

/* A ping to a router or test host that arrives in pieces. */
typedef struct {
    int used, busy, device;
    uint32_t source, dest, id;
    int64_t since;
    size_t total, blocks;     /* the length once the end is here, and pieces of 8 bytes */
    uint8_t have[8192];       /* for each of those */
    uint8_t packet[MCF_ETH + 65536];
} assembly;

/* A link that failed or works again, which routers will notice at a time. */
typedef struct {
    int64_t at;
    int link;
    uint8_t cut;
} change;

struct mcf_fabric {
    const mcf_topology *t;
    mcf_routing *routing, *routing6; /* routing6: NULL if no router has an IPv6 address */
    int64_t announce_at[MCF_MAX_IFACES]; /* when a router next tells the network its IPv6 prefix */
    mcf_manual_routes manual;
    mcf_fabric_callbacks callbacks;
    void *context;
    uint32_t internet_dns;
    int64_t now, now_ns;
    mcf_shaper shaper;
    mcf_pipe links[MCF_MAX_LINKS][2]; /* from a to b, and from b to a */
    mcf_pipe *paths; /* region_count rows, by region sent from, of as many columns */
    uint8_t capturing[MCF_MAX_IFACES];
    switch_state *switches[MCF_MAX_DEVICES];
    router_state *routers[MCF_MAX_DEVICES];
    mcf_dhcp *dhcp[MCF_MAX_IFACES];
    mcf_host_status hosts[MCF_MAX_IFACES];
    dns_client dns[DNS_CLIENTS]; /* which router's address each one asked */
    mcf_probe probe;
    mcf_traffic *traffic;
    mcf_book *egress;
    mcf_firewall *firewall;
    mcf_relay *relay;
    assembly *assemblies[ASSEMBLIES]; /* made when needed */
    uint16_t next_id; /* for packets that are split */
    int probe_device, probe_port; /* 0 for a ping */
    uint32_t probe_to;
    mcf_ip6 probe_to6; /* counts instead with probe.six */
    uint16_t probe_number;
    int64_t probe_sent;
    uint8_t off[MCF_MAX_DEVICES], cut[MCF_MAX_LINKS]; /* cut: also those of a device that is off */
    uint8_t noticed[MCF_MAX_LINKS];                   /* what routers know of 'cut' */
    change *changes;                                  /* those not noticed yet, oldest first */
    int change_count, change_room;
    int64_t reroute_at, rerouted_at; /* reroute_at: INT64_MAX if there is no need */
    int reroutes;
};

static const uint8_t broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static void arrive(mcf_fabric *f, int iface, const uint8_t *frame, size_t n);
static void reach_region(mcf_fabric *f, int iface, uint8_t *p, size_t n);

static void set_time(mcf_fabric *f, int64_t now)
{
    f->now_ns = now;
    f->now = now / 1000000;
}

static void capture(mcf_fabric *f, int iface, const uint8_t *frame, size_t n)
{
    if (f->capturing[iface] && f->callbacks.captured)
        f->callbacks.captured(f->context, iface, frame, n, f->now_ns);
}

mcf_pipe *mcf_fabric_link(mcf_fabric *f, int from)
{
    int link = f->t->ifaces[from].link;
    if (f->t->ifaces[from].vlan)
        from = f->t->ifaces[from].parent;
    return link < 0 ? NULL : &f->links[link][f->t->links[link].b == from];
}

mcf_pipe *mcf_fabric_path(mcf_fabric *f, int from, int to)
{
    return &f->paths[f->t->ifaces[from].region * f->t->region_count + f->t->ifaces[to].region];
}

/* A copy of a frame with this VLAN in its tag, or without a tag if that is 0. */
static uint8_t *change_tag(const uint8_t *frame, size_t *n, int vlan)
{
    const size_t old = mcf_tag_size(frame, *n), added = vlan ? MCF_TAG : 0;
    uint8_t *copy = malloc(*n - old + added);
    if (!copy)
        return NULL;
    memcpy(copy, frame, 12);
    if (vlan) {
        mcf_put16(copy + 12, MCF_TYPE_VLAN);
        mcf_put16(copy + 14, (uint32_t)vlan);
    }
    memcpy(copy + 12 + added, frame + 12 + old, *n - 12 - old);
    *n += added - old;
    return copy;
}

static int tag_of(const uint8_t *frame, size_t n) { return mcf_tag_size(frame, n) ? mcf_get16(frame + 14) & 0xFFF : 0; }

/* Sends a frame out of an interface, along its link to the other end. */
static void leave(mcf_fabric *f, int iface, const uint8_t *frame, size_t n)
{
    mcf_pipe *pipe = mcf_fabric_link(f, iface);
    int peer = mcf_topology_peer(f->t, iface);
    uint8_t *tagged = NULL;
    capture(f, iface, frame, n);
    if (!pipe)
        return;
    if (f->t->ifaces[iface].vlan) {
        if (!(tagged = change_tag(frame, &n, f->t->ifaces[iface].vlan)))
            return;
        frame = tagged;
        capture(f, f->t->ifaces[iface].parent, frame, n);
    }
    const uint64_t dropped = pipe->dropped;
    const int now = mcf_shaper_push(&f->shaper, pipe, peer, frame, n, f->now_ns);
    if (pipe->dropped == dropped) /* what gets lost on the way has left too */
        mcf_book_add(f->egress, iface, frame + mcf_tag_size(frame, n), n - mcf_tag_size(frame, n));
    if (now)
        arrive(f, peer, frame, n);
    free(tagged);
}

/* --- Switch ---------------------------------------------------------------- */

/* The port of a region that leads to the rest of its cloud. */
static int is_gateway(const mcf_fabric *f, int port)
{
    const int peer = mcf_topology_peer(f->t, port);
    return peer >= 0 && f->t->devices[f->t->ifaces[peer].device].type == MCF_BACKBONE;
}

static int region_of(const mcf_fabric *f, int device)
{
    for (int i = 0; i < f->t->iface_count; i++)
        if (f->t->ifaces[i].device == device && is_gateway(f, i))
            return f->t->ifaces[mcf_topology_peer(f->t, i)].region;
    return 0;
}

static mac_entry *mac_set(switch_state *s, const uint8_t *mac)
{
    return s->entries[(mac[3] * 31u + mac[4] * 7u + mac[5]) % MAC_SETS];
}

/* A frame in a switch. A link that carries only one VLAN needs it without a tag, and a trunk with one,
 * so the other kind is made when it is first needed. */
typedef struct {
    const uint8_t *frame;
    size_t length, other_length;
    int vlan; /* 0 on a switch that has none */
    uint8_t *other;
} switched;

static void leave_port(mcf_fabric *f, int port, switched *x)
{
    const int link = f->t->ifaces[port].link;
    if (link < 0 || (x->vlan && !mcf_link_carries(f->t, link, x->vlan)))
        return;
    const int tagged = x->vlan > 1 && f->t->links[link].trunk;
    if (!x->vlan || tagged == (mcf_tag_size(x->frame, x->length) > 0)) {
        leave(f, port, x->frame, x->length);
        return;
    }
    if (!x->other) {
        x->other_length = x->length;
        x->other = change_tag(x->frame, &x->other_length, tagged ? x->vlan : 0);
    }
    if (x->other)
        leave(f, port, x->other, x->other_length);
}

static void forward_frame(mcf_fabric *f, int port, switched *x)
{
    int device = f->t->ifaces[port].device;
    switch_state *s = f->switches[device];
    const uint8_t *frame = x->frame;
    if (!(frame[6] & 1)) { /* learn where the sender is */
        mac_entry *set = mac_set(s, frame + 6), *slot = set;
        for (int i = 0; i < MAC_WAYS; i++) {
            if (set[i].seen && set[i].vlan == x->vlan && !memcmp(set[i].mac, frame + 6, 6)) {
                slot = &set[i];
                break;
            }
            if (set[i].seen < slot->seen)
                slot = &set[i];
        }
        memcpy(slot->mac, frame + 6, 6);
        slot->port = port;
        slot->vlan = x->vlan;
        slot->seen = f->now;
    }
    if (!(frame[0] & 1)) {
        mac_entry *set = mac_set(s, frame);
        for (int i = 0; i < MAC_WAYS; i++)
            if (set[i].seen && set[i].vlan == x->vlan && f->now - set[i].seen < MAC_AGE_MS && !memcmp(set[i].mac, frame, 6)) {
                if (set[i].port != port) {
                    if (f->t->devices[device].type == MCF_REGION && !is_gateway(f, port) && !is_gateway(f, set[i].port))
                        mcf_book_add_region(f->egress, region_of(f, device), region_of(f, device), frame, x->length);
                    leave_port(f, set[i].port, x);
                }
                return;
            }
    }
    for (int i = 0; i < f->t->iface_count; i++)
        if (f->t->ifaces[i].device == device && i != port)
            leave_port(f, i, x);
}

static void switch_frame(mcf_fabric *f, int port, const uint8_t *frame, size_t n)
{
    const int link = f->t->ifaces[port].link, tag = tag_of(frame, n);
    switched x = {.frame = frame, .length = n};
    uint8_t *plain = NULL;
    if (f->t->has_vlans[f->t->ifaces[port].device]) {
        const mcf_link *l = &f->t->links[link];
        /* A device that is in one VLAN cannot get into another by writing tags. */
        if (!l->trunk && tag)
            return;
        x.vlan = l->trunk ? (tag ? tag : 1) : l->vlan ? l->vlan : 1;
        if (x.vlan > MCF_LAST_VLAN || !mcf_link_carries(f->t, link, x.vlan))
            return;
        if (tag < 2 && mcf_tag_size(frame, n)) { /* it says nothing, or VLAN 1, which has no tags here */
            if (!(plain = change_tag(frame, &x.length, 0)))
                return;
            x.frame = plain;
        }
    }
    forward_frame(f, port, &x);
    free(x.other);
    free(plain);
}

/* --- Router: neighbors ----------------------------------------------------- */

static void drop_waiting(neighbor *e)
{
    for (int i = 0; i < e->waiting; i++)
        free(e->packets[i]);
    e->waiting = 0;
}

static neighbor *find_neighbor(router_state *r, int iface, const mcf_ip6 *ip)
{
    for (int i = 0; i < NEIGHBORS; i++) {
        neighbor *e = &r->neighbors[i];
        if (e->used && e->iface == iface && mcf_ip6_same(&e->ip, ip))
            return e;
    }
    return NULL;
}

static neighbor *add_neighbor(router_state *r, int iface, const mcf_ip6 *ip)
{
    neighbor *slot = &r->neighbors[0];
    for (int i = 0; i < NEIGHBORS && slot->used; i++) {
        neighbor *e = &r->neighbors[i];
        if (!e->used || e->time < slot->time)
            slot = e;
    }
    drop_waiting(slot);
    memset(slot, 0, sizeof *slot);
    slot->used = 1;
    slot->iface = iface;
    slot->ip = *ip;
    return slot;
}

static void send_arp(mcf_fabric *f, int iface, int operation, const uint8_t *to, uint32_t ip)
{
    const mcf_iface *i = &f->t->ifaces[iface];
    uint8_t p[60] = {0};
    memcpy(p, to, 6);
    memcpy(p + 6, i->mac, 6);
    mcf_put16(p + 12, MCF_TYPE_ARP);
    memcpy(p + 14, "\0\1\x08\0\6\4", 6);
    mcf_put16(p + 20, (uint32_t)operation);
    memcpy(p + 22, i->mac, 6);
    mcf_put32(p + 28, i->address);
    if (operation == 2)
        memcpy(p + 32, to, 6);
    mcf_put32(p + 38, ip);
    leave(f, iface, p, sizeof p);
}

/* Asks everybody for the MAC address of a neighbor. */
static void ask_for(mcf_fabric *f, int iface, const mcf_ip6 *ip)
{
    uint8_t p[MCF_ND_LARGEST];
    uint32_t old;
    if (mcf_ip6_is_ip(ip, &old))
        send_arp(f, iface, 1, broadcast, old);
    else
        leave(f, iface, p, mcf_nd_ask(p, f->t->ifaces[iface].mac, ip));
}

/* Fills in the Ethernet addresses and sends, asking for the MAC if needed. */
static void send_to_neighbor6(mcf_fabric *f, int iface, const mcf_ip6 *ip, uint8_t *packet, size_t n)
{
    router_state *r = f->routers[f->t->ifaces[iface].device];
    neighbor *e = find_neighbor(r, iface, ip);
    memcpy(packet + 6, f->t->ifaces[iface].mac, 6);
    if (e && e->known) {
        memcpy(packet, e->mac, 6);
        leave(f, iface, packet, n);
        /* Check an old entry while still using it. */
        if (f->now - e->time > NEIGHBOR_AGE_MS) {
            e->known = 0;
            e->tries = 1;
            e->time = f->now;
            ask_for(f, iface, ip);
        }
        return;
    }
    int ask = !e;
    if (!e)
        e = add_neighbor(r, iface, ip);
    uint8_t *copy = e->waiting < WAITING ? malloc(n) : NULL;
    if (copy) {
        memcpy(copy, packet, n);
        e->packets[e->waiting] = copy;
        e->lengths[e->waiting++] = n;
    }
    if (ask) {
        e->tries = 1;
        e->time = f->now;
        ask_for(f, iface, ip);
    }
}

static void send_to_neighbor(mcf_fabric *f, int iface, uint32_t ip, uint8_t *packet, size_t n)
{
    const mcf_ip6 to = mcf_ip6_from_ip(ip);
    send_to_neighbor6(f, iface, &to, packet, n);
}

static void learn_neighbor6(mcf_fabric *f, int iface, const mcf_ip6 *ip, const uint8_t *mac, int create)
{
    router_state *r = f->routers[f->t->ifaces[iface].device];
    if (mac[0] & 1)
        return;
    neighbor *e = find_neighbor(r, iface, ip);
    if (!e && !create)
        return;
    if (!e)
        e = add_neighbor(r, iface, ip);
    memcpy(e->mac, mac, 6);
    e->known = 1;
    e->time = f->now;
    /* Take the list first, since sending can lead back here. */
    uint8_t *packets[WAITING];
    size_t lengths[WAITING];
    int count = e->waiting;
    memcpy(packets, e->packets, sizeof packets);
    memcpy(lengths, e->lengths, sizeof lengths);
    e->waiting = 0;
    for (int k = 0; k < count; k++) {
        memcpy(packets[k], mac, 6);
        leave(f, iface, packets[k], lengths[k]);
        free(packets[k]);
    }
}

static void learn_neighbor(mcf_fabric *f, int iface, uint32_t ip, const uint8_t *mac)
{
    const mcf_iface *i = &f->t->ifaces[iface];
    const mcf_ip6 address = mcf_ip6_from_ip(ip);
    if (!((ip ^ i->address) & i->mask) && ip != i->address)
        learn_neighbor6(f, iface, &address, mac, 1);
}

/* Sends a packet from one region of a backbone to another. */
static void cross_backbone(mcf_fabric *f, int from, int to, uint8_t *p, size_t n)
{
    /* Targets below zero are regions; the others are the far ends of links. */
    mcf_pipe *path = mcf_fabric_path(f, from, to);
    const uint64_t dropped = path->dropped;
    const int now = mcf_shaper_push(&f->shaper, path, -1 - to, p, n, f->now_ns);
    if (path->dropped == dropped)
        mcf_book_add_region(f->egress, f->t->ifaces[from].region, f->t->ifaces[to].region, p, n);
    if (now)
        reach_region(f, to, p, n);
}

/* --- Router: packets --------------------------------------------------------- */

static void route(mcf_fabric *f, int device, int from, uint8_t *p, size_t n);
static void to_router6(mcf_fabric *f, int device, int iface, const mcf_ip6 *answer_from, uint8_t *p, size_t n);
static int own_address6(const mcf_fabric *f, int device, const mcf_ip6 *ip);
static int is_backbone(const mcf_fabric *f, int device);

static void to_internet(mcf_fabric *f, int device, const uint8_t *p, size_t n)
{
    for (int i = 0; i < f->t->iface_count && f->t->devices[device].type == MCF_ROUTER; i++)
        if (f->t->ifaces[i].device == device && f->t->ifaces[i].nat)
            mcf_book_add(f->egress, i, p, n);
    if (is_backbone(f, device)) {
        const int i = mcf_routing_find(f->routing, device, mcf_get32(p + 26)).iface;
        if (i >= 0)
            mcf_book_add_region(f->egress, f->t->ifaces[i].region, f->t->region_count, p, n);
    }
    f->callbacks.to_internet(f->context, device, p, n);
}

/* Which of the router's interfaces is on the network with this address? */
static int iface_toward(const mcf_fabric *f, int device, uint32_t ip) { return mcf_topology_toward(f->t, device, ip); }

static int own_address(const mcf_fabric *f, int device, uint32_t ip)
{
    for (int i = 0; i < f->t->iface_count; i++)
        if (f->t->ifaces[i].device == device && ip && f->t->ifaces[i].address == ip)
            return 1;
    return 0;
}

static int is_test(const mcf_fabric *f, int device) { return f->t->devices[device].type == MCF_TEST; }

/* The port that a TCP probe comes from. Each has its own. */
static uint16_t probe_port(const mcf_fabric *f) { return (uint16_t)(PROBE_PORTS + f->probe_number % 16384); }
static uint32_t probe_sequence(const mcf_fabric *f) { return (uint32_t)PROBE_ID << 16 | f->probe_number; }

/* Notes the answer to a probe, given what was sent: its protocol, the first 8 bytes
 * of its ICMP or TCP part, and the address it went to. */
static void answer_probe(mcf_fabric *f, int device, mcf_probe_state state, int code, uint32_t from, uint32_t to,
                         int protocol, const uint8_t *sent)
{
    int same = f->probe_port ? protocol == MCF_TCP && mcf_get16(sent) == probe_port(f) && mcf_get16(sent + 2) == f->probe_port &&
                                   mcf_get32(sent + 4) == probe_sequence(f)
                             : protocol == MCF_ICMP && mcf_get16(sent + 4) == PROBE_ID && mcf_get16(sent + 6) == f->probe_number;
    /* Test hosts and routers say that a port is closed with an ICMP message. */
    if (f->probe_port && state == MCF_PROBE_UNREACHABLE && code == 3 && from == to)
        state = MCF_PROBE_REFUSED;
    if (f->probe.state == MCF_PROBE_WAITING && !f->probe.six && device == f->probe_device && to == f->probe_to && same)
        f->probe = (mcf_probe){.state = state, .from = from, .code = code, .time_ns = f->now_ns - f->probe_sent};
}

/* Sends a TCP packet without data for a probe. */
static void send_tcp(mcf_fabric *f, int device, int iface, uint32_t source, int ttl, uint32_t sequence, int flags)
{
    enum { OPTION = 4 }; /* the largest segment, which every real SYN has */
    uint8_t p[MCF_ETH + MCF_IP_HEADER + 20 + OPTION] = {0}, *tcp = p + MCF_ETH + MCF_IP_HEADER;
    size_t length = flags & SYN ? 20 + OPTION : 20;
    mcf_put16(tcp, probe_port(f));
    mcf_put16(tcp + 2, (uint32_t)f->probe_port);
    mcf_put32(tcp + 4, sequence);
    tcp[12] = (uint8_t)(length / 4 << 4);
    tcp[13] = (uint8_t)flags;
    if (flags & SYN) {
        mcf_put16(tcp + 14, 64240);
        mcf_put32(tcp + 20, 0x02040000 | 1460);
    }
    mcf_ip_header(p, broadcast, f->t->ifaces[iface].mac, MCF_TCP, source, f->probe_to, length);
    mcf_put16(tcp + 16, mcf_checksum(mcf_sum((uint32_t)(MCF_TCP + length), p + 26, 8 + length)));
    p[22] = (uint8_t)(ttl + 1); /* routing it lowers this, and corrects the checksum */
    mcf_firewall_sent(f->firewall, device, p, MCF_ETH + MCF_IP_HEADER + length, f->now);
    route(f, device, iface, p, MCF_ETH + MCF_IP_HEADER + length);
}

/* Whether a TCP packet to a device itself answers its probe. */
static int hear_tcp(mcf_fabric *f, int device, int iface, const uint8_t *p, size_t n, size_t l4)
{
    const uint8_t *tcp = p + l4;
    uint32_t from = mcf_get32(p + 26);
    if (n < l4 + 20 || f->probe.state != MCF_PROBE_WAITING || f->probe.six || !f->probe_port || device != f->probe_device ||
        from != f->probe_to || mcf_get16(tcp) != f->probe_port || mcf_get16(tcp + 2) != probe_port(f) ||
        mcf_get32(tcp + 8) != probe_sequence(f) + 1 || !(tcp[13] & ACK) || !(tcp[13] & (SYN | RST)) ||
        mcf_checksum(mcf_sum(mcf_sum((uint32_t)(MCF_TCP + n - l4), p + 26, 8), tcp, n - l4)) != 0)
        return 0;
    int refused = tcp[13] & RST;
    f->probe = (mcf_probe){.state = refused ? MCF_PROBE_REFUSED : MCF_PROBE_REPLY, .from = from, .time_ns = f->now_ns - f->probe_sent};
    if (!refused) /* so that it does not wait for the rest */
        send_tcp(f, device, iface, mcf_get32(p + 30), 64, probe_sequence(f) + 1, RST);
    return 1;
}

/* An ICMP message to a device itself, already checked, that is not a ping. */
static void hear_answer(mcf_fabric *f, int device, const uint8_t *p, size_t n, size_t l4)
{
    uint32_t from = mcf_get32(p + 26);
    if (p[l4] == 0)
        answer_probe(f, device, MCF_PROBE_REPLY, 0, from, from, MCF_ICMP, p + l4);
    if ((p[l4] != 3 && p[l4] != 11) || n < l4 + 8 + MCF_IP_HEADER)
        return;
    const uint8_t *quoted = p + l4 + 8;
    size_t header = (size_t)(quoted[0] & 15) * 4;
    if (header >= MCF_IP_HEADER && n >= l4 + 8 + header + 8)
        mcf_traffic_hear_error(f->traffic, device, p[l4], p[l4 + 1], mcf_get16(p + l4 + 6), quoted, f->now_ns);
    if (header >= MCF_IP_HEADER && n >= l4 + 8 + header + 8 && (quoted[9] != MCF_ICMP || quoted[header] == 8))
        answer_probe(f, device, p[l4] == 3 ? MCF_PROBE_UNREACHABLE : MCF_PROBE_EXPIRED, p[l4 + 1], from,
                     mcf_get32(quoted + 16), quoted[9], quoted + header);
}

static int is_backbone(const mcf_fabric *f, int device)
{
    return f->t->devices[device].type == MCF_BACKBONE;
}

/* Tells the sender of p why it could not be delivered. 'at' is the interface
 * where that was noticed, which matters only on a backbone, or -1. 'mtu' is the
 * size that would fit, if that is the reason, or 0. */
static void send_report(mcf_fabric *f, int device, int at, uint8_t type, uint8_t code, size_t mtu,
                        const uint8_t *p, size_t n)
{
    router_state *r = f->routers[device];
    uint32_t source = mcf_get32(p + 26), dest = mcf_get32(p + 30);
    size_t header = (size_t)(p[14] & 15) * 4;
    mcf_route way = mcf_routing_find(f->routing, device, source);
    int out = way.iface;
    if (own_address(f, device, source) && n >= MCF_ETH + header + 8)
        mcf_traffic_hear_error(f->traffic, device, type, code, (unsigned)mtu, p + MCF_ETH, f->now_ns);
    if (own_address(f, device, source) && n >= MCF_ETH + header + 8)
        answer_probe(f, device, MCF_PROBE_UNREACHABLE, code, source, dest, p[23], p + MCF_ETH + header);
    if (out < 0 || own_address(f, device, source) || dest >> 28 == 14 || dest == 0xFFFFFFFFu ||
        mcf_get16(p + 20) & 0x1FFF)
        return;
    /* Never report an error about an error. */
    if (p[23] == MCF_ICMP && (n < MCF_ETH + header + 1 ||
                              (p[MCF_ETH + header] != 8 && p[MCF_ETH + header] != 0)))
        return;
    if (f->now / 1000 != r->error_second) {
        r->error_second = f->now / 1000;
        r->errors = 0;
    }
    if (r->errors++ >= ERRORS_PER_SECOND)
        return;
    uint8_t e[MCF_ETH + MCF_IP_HEADER + 8 + 68] = {0};
    size_t quote = n - MCF_ETH < header + 8 ? n - MCF_ETH : header + 8;
    uint8_t *icmp = e + MCF_ETH + MCF_IP_HEADER;
    icmp[0] = type;
    icmp[1] = code;
    mcf_put16(icmp + 6, (uint32_t)mtu);
    memcpy(icmp + 8, p + MCF_ETH, quote);
    mcf_put16(icmp + 2, mcf_checksum(mcf_sum(0, icmp, 8 + quote)));
    int far = is_backbone(f, device) && at >= 0 && at != out;
    /* The router answers from the address that was asked for, if it was its own. */
    uint32_t from = own_address(f, device, dest) ? dest : f->t->ifaces[far ? at : out].address;
    mcf_ip_header(e, broadcast, broadcast, MCF_ICMP, from, source, 8 + quote);
    n = MCF_ETH + MCF_IP_HEADER + 8 + quote;
    if (far)
        cross_backbone(f, at, out, e, n);
    else
        send_to_neighbor(f, out, way.via, e, n);
}

static void send_error(mcf_fabric *f, int device, int at, uint8_t type, uint8_t code, const uint8_t *p,
                       size_t n)
{
    send_report(f, device, at, type, code, 0, p, n);
}

static size_t least_mtu(size_t mtu, const mcf_pipe *pipe)
{
    return pipe && mcf_settings_mtu(&pipe->settings) < mtu ? mcf_settings_mtu(&pipe->settings) : mtu;
}

/* Sends a packet on from a router: out of an interface, or across a backbone to
 * that one, or to the internet if 'out' is -1. If it is too big, it is split, or its sender is told if it must not be.
 * What comes from the internet is always split, since its sender cannot be told. */
static void send_on(mcf_fabric *f, int device, int from, int out, uint32_t via, uint8_t *p, size_t n)
{
    int cross = is_backbone(f, device) && from >= 0 && out >= 0 && from != out;
    size_t mtu = out < 0 ? MCF_MTU : least_mtu(MCF_HIGHEST_MTU, mcf_fabric_link(f, out));
    if (cross)
        mtu = least_mtu(mtu, mcf_fabric_path(f, from, out));
    size_t header = (size_t)(p[14] & 15) * 4, rest = n - MCF_ETH - header, step = rest;
    uint32_t bits = mcf_get16(p + 20);
    uint8_t piece[MCF_ETH_MAX], *q = p;
    if (n - MCF_ETH > mtu) {
        if (bits & 0x4000 && from >= 0 && !own_address(f, device, mcf_get32(p + 26))) {
            send_report(f, device, from, 3, 4, mtu, p, n);
            return;
        }
        if (bits & 0x4000) /* such packets need no number of their own */
            mcf_put16(p + 18, ++f->next_id);
        step = (mtu - header) & ~(size_t)7;
        q = piece;
        memcpy(q, p, MCF_ETH + header);
    }
    for (size_t at = 0; !at || at < rest; at += step) {
        size_t length = rest - at < step ? rest - at : step;
        if (q != p) {
            memcpy(q + MCF_ETH + header, p + MCF_ETH + header + at, length);
            mcf_put16(q + 16, (uint32_t)(header + length));
            mcf_put16(q + 20, ((bits & 0x1FFF) + (uint32_t)(at / 8)) | (at + length < rest ? 0x2000 : bits & 0x2000));
            mcf_put16(q + 24, 0);
            mcf_put16(q + 24, mcf_checksum(mcf_sum(0, q + MCF_ETH, header)));
        }
        if (out < 0)
            to_internet(f, device, q, MCF_ETH + header + length);
        else if (cross)
            cross_backbone(f, from, out, q, MCF_ETH + header + length);
        else
            send_to_neighbor(f, out, via, q, MCF_ETH + header + length);
        if (!step)
            break; /* only a header */
    }
}

static int address_taken(void *context, uint32_t ip, const uint8_t mac[6])
{
    mcf_fabric *f = context;
    const mcf_ip6 address = mcf_ip6_from_ip(ip);
    for (int d = 0; d < f->t->device_count; d++) {
        if (!f->routers[d])
            continue;
        for (int i = 0; i < NEIGHBORS; i++) {
            const neighbor *e = &f->routers[d]->neighbors[i];
            if (e->used && e->known && mcf_ip6_same(&e->ip, &address) && f->now - e->time < 2 * NEIGHBOR_AGE_MS &&
                memcmp(e->mac, mac, 6) != 0)
                return 1;
        }
    }
    return 0;
}

/* Everybody on a network must use the same size, so the smallest link decides. */
static size_t network_mtu(const mcf_fabric *f, int iface)
{
    size_t mtu = MCF_HIGHEST_MTU;
    for (int i = 0; i < f->t->link_count; i++)
        if (mcf_link_in_lan(f->t, i, f->t->ifaces[iface].lan))
            mtu = least_mtu(least_mtu(mtu, &f->links[i][0]), &f->links[i][1]);
    return mtu;
}

static void handle_dhcp(mcf_fabric *f, int iface, const uint8_t *message, size_t n)
{
    uint8_t e[MCF_ETH + MCF_IP_HEADER + 8 + MCF_DHCP_REPLY];
    uint8_t *udp = e + MCF_ETH + MCF_IP_HEADER;
    uint32_t reserved = 0, to;
    if (n < 240)
        return;
    /* A reservation is for whichever VM is plugged in at that host. */
    for (int i = 0; i < f->t->reservation_count; i++) {
        const mcf_reservation *r = &f->t->reservations[i];
        if (r->router_iface == iface && f->hosts[r->host_iface].has_mac &&
            !memcmp(f->hosts[r->host_iface].mac, message + 28, 6))
            reserved = r->address;
    }
    f->dhcp[iface]->mtu = (unsigned)network_mtu(f, iface);
    size_t length = mcf_dhcp_handle(f->dhcp[iface], message, n, reserved, f->now, udp + 8, &to);
    if (!length)
        return;
    const mcf_iface *i = &f->t->ifaces[iface];
    mcf_put16(udp, 67);
    mcf_put16(udp + 2, 68);
    mcf_put16(udp + 4, (uint32_t)(8 + length));
    mcf_put16(udp + 6, 0); /* no checksum, which IPv4 allows */
    mcf_ip_header(e, to == 0xFFFFFFFFu ? broadcast : message + 28, i->mac, MCF_UDP, i->address,
                  to, 8 + length);
    leave(f, iface, e, MCF_ETH + MCF_IP_HEADER + 8 + length);
}

/* Changes an address in a packet and corrects the checksums that cover it. */
static void rewrite_address(uint8_t *p, size_t n, size_t offset, uint32_t ip)
{
    size_t l4 = MCF_ETH + (size_t)(p[14] & 15) * 4;
    size_t check = p[23] == MCF_TCP ? l4 + 16 : l4 + 6;
    uint8_t old[4];
    memcpy(old, p + offset, 4);
    mcf_put32(p + offset, ip);
    size_t fields[2] = {MCF_ETH + 10, check};
    for (int i = 0; i < 2; i++) {
        uint8_t *c = p + fields[i];
        if (fields[i] + 2 > n || (i && p[23] == MCF_UDP && !mcf_get16(c)))
            continue;
        uint32_t sum = (uint16_t)~mcf_get16(c);
        sum += (uint16_t)~mcf_get16(old) + (uint32_t)(uint16_t)~mcf_get16(old + 2);
        uint16_t value = mcf_checksum(mcf_sum(sum, p + offset, 4));
        mcf_put16(c, i && p[23] == MCF_UDP && !value ? 0xFFFF : value);
    }
}

/* The router through which this address may use the internet, or -1. Only lab
 * machines may, since replies must find them again. On a backbone, each region
 * has its own setting. If it is another router, 'way' is the way there. */
static int find_exit(const mcf_fabric *f, int device, uint32_t source, mcf_route *way)
{
    int i = mcf_routing_find(f->routing, device, source).iface;
    if (i < 0 || is_test(f, device))
        return -1;
    if (is_backbone(f, device))
        return f->t->ifaces[i].nat ? device : -1;
    return mcf_routing_exit(f->routing, device, way);
}

static dns_client *find_dns_client(mcf_fabric *f, uint32_t ip, int port)
{
    return &f->dns[(ip * 31u + (uint32_t)port) % DNS_CLIENTS];
}

static void to_router(mcf_fabric *f, int device, int iface, uint8_t *p, size_t n);

/* Keeps a piece of a ping, and answers the ping once it is whole. */
static void assemble(mcf_fabric *f, int device, int iface, const uint8_t *p, size_t n)
{
    size_t header = (size_t)(p[14] & 15) * 4, length = n - MCF_ETH - header;
    uint32_t bits = mcf_get16(p + 20), source = mcf_get32(p + 26), dest = mcf_get32(p + 30), id = mcf_get16(p + 18);
    size_t at = (bits & 0x1FFF) * 8;
    assembly *a = NULL;
    int slot = -1;
    if (!length || at + length > 65535 - MCF_IP_HEADER || (bits & 0x2000 && length % 8))
        return;
    for (int i = 0; i < ASSEMBLIES && !a; i++) {
        assembly *x = f->assemblies[i];
        if (x && x->used && x->device == device && x->source == source && x->dest == dest && x->id == id &&
            f->now - x->since < ASSEMBLY_MS)
            a = x;
        else if (!x || (!x->busy && (slot < 0 || (f->assemblies[slot] && (!x->used || x->since < f->assemblies[slot]->since)))))
            slot = i;
    }
    if (!a) {
        if (slot < 0 || (!f->assemblies[slot] && !(f->assemblies[slot] = calloc(1, sizeof *a))))
            return;
        a = f->assemblies[slot];
        memset(a, 0, offsetof(assembly, packet));
        a->used = 1;
        a->device = device;
        a->source = source;
        a->dest = dest;
        a->id = id;
        a->since = f->now;
    }
    if (a->busy)
        return;
    memcpy(a->packet + MCF_ETH + MCF_IP_HEADER + at, p + MCF_ETH + header, length);
    for (size_t b = at / 8; b < (at + length + 7) / 8; b++) {
        a->blocks += !a->have[b];
        a->have[b] = 1;
    }
    if (!(bits & 0x2000))
        a->total = at + length;
    if (!a->total || a->blocks != (a->total + 7) / 8)
        return;
    mcf_ip_header(a->packet, p, p + 6, MCF_ICMP, source, dest, a->total);
    a->busy = 1; /* the answer can lead back here */
    to_router(f, device, iface, a->packet, MCF_ETH + MCF_IP_HEADER + a->total);
    a->busy = a->used = 0;
}

/* A packet addressed to the router itself. */
static void to_router(mcf_fabric *f, int device, int iface, uint8_t *p, size_t n)
{
    size_t l4 = MCF_ETH + (size_t)(p[14] & 15) * 4;
    uint32_t source = mcf_get32(p + 26), dest = mcf_get32(p + 30);
    int fragment = mcf_get16(p + 20) & 0x3FFF;
    if (is_test(f, device) && mcf_relay_take(f->relay, device, p, n, l4, f->now_ns)) {
        route(f, device, iface, p, n);
        return;
    }
    if (p[23] == MCF_UDP && !fragment && mcf_traffic_hear(f->traffic, device, p, n, l4, f->now_ns))
        return;
    if (p[23] == MCF_ICMP) {
        if (fragment) {
            assemble(f, device, iface, p, n);
            return;
        }
        if (n < l4 + 8 || mcf_checksum(mcf_sum(0, p + l4, n - l4)) != 0)
            return;
        if (p[l4] != 8) {
            if (!mcf_traffic_hear(f->traffic, device, p, n, l4, f->now_ns))
                hear_answer(f, device, p, n, l4);
            return;
        }
        p[l4] = 0; /* echo request becomes echo reply */
        mcf_put16(p + l4 + 2, 0);
        mcf_put16(p + l4 + 2, mcf_checksum(mcf_sum(0, p + l4, n - l4)));
        mcf_put32(p + 26, dest);
        mcf_put32(p + 30, source);
        p[22] = 65; /* routing it lowers this to the usual 64 */
        route(f, device, iface, p, n);
        return;
    }
    if (p[23] == MCF_TCP && !fragment && (hear_tcp(f, device, iface, p, n, l4) ||
                                          mcf_traffic_hear(f->traffic, device, p, n, l4, f->now_ns)))
        return;
    if (n >= l4 + 8 && !fragment && (p[23] == MCF_UDP || p[23] == MCF_TCP)) {
        uint16_t port = mcf_get16(p + l4 + 2);
        if (p[23] == MCF_UDP && port == 67 && f->dhcp[iface] &&
            (!source || iface_toward(f, device, source) == iface)) {
            size_t length = mcf_get16(p + l4 + 4);
            if (length >= 8 && l4 + length <= n)
                handle_dhcp(f, iface, p + l4 + 8, length - 8);
            return;
        }
        /* The router asks for its own neighbors, wherever the internet is, so
         * a query does not cross the lab. */
        mcf_route way;
        int out = port == 53 && dest == f->t->ifaces[iface].address &&
                  iface_toward(f, device, source) == iface ? find_exit(f, device, source, &way) : -1;
        if (out >= 0) {
            int client = mcf_get16(p + l4);
            *find_dns_client(f, source, client) = (dns_client){source, client, iface};
            rewrite_address(p, n, 30, f->internet_dns);
            to_internet(f, out, p, n);
            return;
        }
    }
    if (dest != 0xFFFFFFFFu)
        send_error(f, device, iface, 3, 3, p, n); /* "port unreachable": connection refused */
}

/* Addresses that must never be looked for outside the lab, because they could
 * reach this computer or the network it is on. */
static int is_private(uint32_t ip)
{
    static const struct { uint32_t network; int bits; } ranges[] = {
        {0x00000000, 8}, {0x0A000000, 8}, {0x64400000, 10}, {0x7F000000, 8}, {0xA9FE0000, 16},
        {0xAC100000, 12}, {0xC0000000, 24}, {0xC0000200, 24}, {0xC0A80000, 16},
        {0xC6120000, 15}, {0xC6336400, 24}, {0xCB007100, 24}, {0xE0000000, 3}};
    for (size_t i = 0; i < sizeof ranges / sizeof *ranges; i++)
        if (!((ip ^ ranges[i].network) >> (32 - ranges[i].bits)))
            return 1;
    return 0;
}

/* Forwards a packet that is at interface 'from', or -1 if it came from the
 * internet. */
static void route(mcf_fabric *f, int device, int from, uint8_t *p, size_t n)
{
    uint32_t source = mcf_get32(p + 26), dest = mcf_get32(p + 30);
    size_t header = (size_t)(p[14] & 15) * 4;
    if (p[22] <= 1) {
        send_error(f, device, from, 11, 0, p, n);
        return;
    }
    mcf_route way = mcf_routing_find(f->routing, device, dest);
    int out = way.iface, away = -1;
    if (out < 0) {
        /* What is in the lab stays there, also while there is no way to it. */
        away = from < 0 || mcf_routing_known(f->routing, dest) ? -1 : find_exit(f, device, source, &way);
        if (away < 0)
            send_error(f, device, from, 3, 0, p, n);
        else if (is_private(dest))
            send_error(f, device, from, 3, 13, p, n);
        else
            goto forward;
        return;
    }
    if (dest == (f->t->ifaces[out].address | ~f->t->ifaces[out].mask) ||
        dest == (f->t->ifaces[out].address & f->t->ifaces[out].mask))
        return;
forward:
    p[22]--;
    mcf_put16(p + 24, 0);
    mcf_put16(p + 24, mcf_checksum(mcf_sum(0, p + MCF_ETH, header)));
    send_on(f, device, from, away == device ? -1 : way.iface, way.via, p, n);
}

/* A packet has crossed the backbone to a region. */
static void reach_region(mcf_fabric *f, int iface, uint8_t *p, size_t n)
{
    int device = f->t->ifaces[iface].device;
    if (mcf_get16(p + 12) == MCF_TYPE_IP6) {
        const mcf_ip6 dest = mcf_ip6_at(p + MCF_IP6_DEST);
        if (own_address6(f, device, &dest))
            to_router6(f, device, iface, &dest, p, n);
        else
            send_to_neighbor6(f, iface, &dest, p, n);
    } else if (own_address(f, device, mcf_get32(p + 30)))
        to_router(f, device, iface, p, n);
    else
        send_to_neighbor(f, iface, mcf_get32(p + 30), p, n);
}

/* Checks an IPv4 packet and trims Ethernet padding. Returns 0 if it is bad. */
static size_t check_packet(const uint8_t *p, size_t n)
{
    if (n < MCF_ETH + MCF_IP_HEADER || p[14] >> 4 != 4)
        return 0;
    size_t header = (size_t)(p[14] & 15) * 4, total = mcf_get16(p + 16);
    if (header < MCF_IP_HEADER || total < header || total > n - MCF_ETH ||
        mcf_checksum(mcf_sum(0, p + MCF_ETH, header)) != 0)
        return 0;
    return MCF_ETH + total;
}

/* Whether a router lets a packet in, also one for itself. DHCP always works. */
static int let_in(mcf_fabric *f, int device, int iface, const uint8_t *p, size_t n)
{
    const size_t l4 = MCF_ETH + (size_t)(p[14] & 15) * 4;
    const uint32_t dest = mcf_get32(p + 30);
    if (f->t->devices[device].type != MCF_ROUTER)
        return 1;
    if (p[23] == MCF_UDP && !(mcf_get16(p + 20) & 0x1FFF) && n >= l4 + 8 && mcf_get16(p + l4 + 2) == 67 &&
        (dest == 0xFFFFFFFFu || own_address(f, device, dest)))
        return 1;
    const mcf_verdict verdict = mcf_firewall_judge(f->firewall, device, p, n, f->now);
    if (verdict == MCF_REJECT)
        send_error(f, device, iface, 3, 13, p, n);
    return verdict == MCF_ALLOW;
}

/* --- Router: IPv6 -------------------------------------------------------------- */

static int own_address6(const mcf_fabric *f, int device, const mcf_ip6 *ip)
{
    for (int i = 0; i < f->t->iface_count; i++)
        if (f->t->ifaces[i].device == device && f->t->ifaces[i].bits6 && mcf_ip6_same(&f->t->ifaces[i].address6, ip))
            return 1;
    return 0;
}

/* Whether a packet at one region of a backbone goes on to another. */
static int crosses6(const mcf_fabric *f, int device, int from, mcf_route6 way) { return is_backbone(f, device) && from >= 0 && from != way.iface; }

/* Sends a packet to a neighbor, to the next router on its way, or from a region to another. */
static void send_on6(mcf_fabric *f, int device, int from, mcf_route6 way, uint8_t *p, size_t n)
{
    if (crosses6(f, device, from, way))
        cross_backbone(f, from, way.iface, p, n);
    else
        send_to_neighbor6(f, way.iface, &way.via, p, n);
}

/* The way from a router to an address. A link-local one is on the network where it was seen. */
static mcf_route6 find_way6(const mcf_fabric *f, int device, int iface, const mcf_ip6 *dest)
{
    return mcf_ip6_is_local(dest) ? (mcf_route6){iface, *dest} : mcf_routing_find6(f->routing6, device, dest);
}

/* Notes the answer to a probe, given the IPv6 packet that was sent, without its Ethernet header. */
static void answer_probe6(mcf_fabric *f, int device, mcf_probe_state state, int code, const mcf_ip6 *from, const uint8_t *sent)
{
    const mcf_ip6 to = mcf_ip6_at(sent + 24);
    const uint8_t *l4 = sent + MCF_IP6_HEADER;
    const int same = f->probe_port ? sent[6] == MCF_TCP && mcf_get16(l4) == probe_port(f) && mcf_get16(l4 + 2) == f->probe_port &&
                                         mcf_get32(l4 + 4) == probe_sequence(f)
                                   : sent[6] == MCF_ICMP6 && l4[0] == MCF_IP6_PING && mcf_get16(l4 + 4) == PROBE_ID && mcf_get16(l4 + 6) == f->probe_number;
    if (f->probe.state != MCF_PROBE_WAITING || !f->probe.six || device != f->probe_device || !mcf_ip6_same(&to, &f->probe_to6) || !same)
        return;
    if (f->probe_port && state == MCF_PROBE_UNREACHABLE && code == 4 && mcf_ip6_same(from, &to))
        state = MCF_PROBE_REFUSED;
    /* No way, not allowed, not possible from there, nobody has it, no port; as IPv4 numbers them. */
    static const int codes[] = {0, 13, 0, 1, 3};
    f->probe = (mcf_probe){.state = state, .code = code >= 0 && code < 5 ? codes[code] : 2, .time_ns = f->now_ns - f->probe_sent, .six = 1, .from6 = *from};
}

/* Tells the sender of p why it could not be delivered. 'at' is where the packet came in, or
 * where its destination was looked for. 'mtu' matters only if it was too big. */
static void send_error6(mcf_fabric *f, int device, int at, int type, int code, size_t mtu, const uint8_t *p, size_t n)
{
    router_state *r = f->routers[device];
    const mcf_ip6 source = mcf_ip6_at(p + MCF_IP6_SOURCE), dest = mcf_ip6_at(p + MCF_IP6_DEST);
    const mcf_route6 way = find_way6(f, device, at, &source);
    int protocol = -1;
    const size_t inner = mcf_ip6_inner(p, n, &protocol);
    if (own_address6(f, device, &source) && n >= MCF_ETH + MCF_IP6_HEADER + 8) {
        mcf_traffic_hear_error(f->traffic, device, type, code, (unsigned)mtu, p + MCF_ETH, f->now_ns);
        answer_probe6(f, device, type == MCF_IP6_EXPIRED ? MCF_PROBE_EXPIRED : MCF_PROBE_UNREACHABLE, code, &source, p + MCF_ETH);
    }
    if (way.iface < 0 || mcf_ip6_is_none(&source) || source.b[0] == 0xFF || dest.b[0] == 0xFF || own_address6(f, device, &source))
        return;
    /* Never report an error about an error. */
    if (inner && protocol == MCF_ICMP6 && (n <= inner || p[inner] < 128 || p[inner] == MCF_ND_REDIRECT))
        return;
    if (f->now / 1000 != r->error_second) {
        r->error_second = f->now / 1000;
        r->errors = 0;
    }
    if (r->errors++ >= ERRORS_PER_SECOND)
        return;
    /* As much of the packet as fits everywhere. */
    enum { HEADERS = MCF_ETH + MCF_IP6_HEADER + 8, QUOTE = MCF_IP6_LOWEST_MTU - MCF_IP6_HEADER - 8 };
    uint8_t e[HEADERS + QUOTE] = {0};
    const size_t quote = n - MCF_ETH < QUOTE ? n - MCF_ETH : QUOTE;
    e[HEADERS - 8] = (uint8_t)type;
    e[HEADERS - 7] = (uint8_t)code;
    mcf_put32(e + HEADERS - 4, (uint32_t)mtu);
    memcpy(e + HEADERS, p + MCF_ETH, quote);
    mcf_ip6_wrap(e, broadcast, broadcast, MCF_ICMP6, own_address6(f, device, &dest) ? &dest :
                 &f->t->ifaces[crosses6(f, device, at, way) ? at : way.iface].address6, &source, 8 + quote);
    mcf_icmp6_sign(e, HEADERS + quote);
    send_on6(f, device, at, way, e, HEADERS + quote);
}

/* Routers do not split IPv6 packets. The sender does, once it is told what fits. Returns 0 if this one does not. */
static int is_small6(mcf_fabric *f, int device, int from, mcf_route6 way, const uint8_t *p, size_t n)
{
    size_t mtu = least_mtu(MCF_HIGHEST_MTU, mcf_fabric_link(f, way.iface));
    if (crosses6(f, device, from, way))
        mtu = least_mtu(mtu, mcf_fabric_path(f, from, way.iface));
    if (n - MCF_ETH > mtu)
        send_error6(f, device, from, MCF_IP6_TOO_BIG, 0, mtu, p, n);
    return n - MCF_ETH <= mtu;
}

static void route6(mcf_fabric *f, int device, int from, uint8_t *p, size_t n)
{
    const mcf_ip6 dest = mcf_ip6_at(p + MCF_IP6_DEST);
    if (p[MCF_IP6_HOPS] <= 1) {
        send_error6(f, device, from, MCF_IP6_EXPIRED, 0, 0, p, n);
        return;
    }
    const mcf_route6 way = mcf_routing_find6(f->routing6, device, &dest);
    if (way.iface < 0) { /* also what is not in the lab, since IPv6 does not reach the internet */
        send_error6(f, device, from, MCF_IP6_UNREACHABLE, 0, 0, p, n);
        return;
    }
    if (!is_small6(f, device, from, way, p, n))
        return;
    p[MCF_IP6_HOPS]--;
    send_on6(f, device, from, way, p, n);
}

/* Sends a TCP packet without data for a probe. */
static void send_tcp6(mcf_fabric *f, int device, const mcf_ip6 *source, int ttl, uint32_t sequence, int flags)
{
    enum { OPTION = 4 }; /* the largest segment, which every real SYN has */
    uint8_t p[MCF_ETH + MCF_IP6_HEADER + 20 + OPTION] = {0}, *tcp = p + MCF_ETH + MCF_IP6_HEADER;
    const size_t length = flags & SYN ? 20 + OPTION : 20;
    mcf_put16(tcp, probe_port(f));
    mcf_put16(tcp + 2, (uint32_t)f->probe_port);
    mcf_put32(tcp + 4, sequence);
    tcp[12] = (uint8_t)(length / 4 << 4);
    tcp[13] = (uint8_t)flags;
    if (flags & SYN) {
        mcf_put16(tcp + 14, 64240);
        mcf_put32(tcp + 20, 0x02040000 | 1440);
    }
    mcf_ip6_wrap(p, broadcast, broadcast, MCF_TCP, source, &f->probe_to6, length);
    mcf_put16(tcp + 16, mcf_checksum(mcf_sum((uint32_t)(MCF_TCP + length), p + MCF_IP6_SOURCE, 32 + length)));
    p[MCF_IP6_HOPS] = (uint8_t)(ttl + 1); /* routing it lowers this */
    mcf_firewall_sent(f->firewall, device, p, MCF_ETH + MCF_IP6_HEADER + length, f->now);
    route6(f, device, -1, p, MCF_ETH + MCF_IP6_HEADER + length);
}

/* Whether a packet to a device itself answers its probe. 'p' is right if it is of ICMPv6. */
static int hear_answer6(mcf_fabric *f, int device, const uint8_t *p, size_t n)
{
    enum { L4 = MCF_ETH + MCF_IP6_HEADER };
    const mcf_ip6 from = mcf_ip6_at(p + MCF_IP6_SOURCE), to = mcf_ip6_at(p + MCF_IP6_DEST);
    const uint8_t *l4 = p + L4;
    if (f->probe.state != MCF_PROBE_WAITING || !f->probe.six || device != f->probe_device || n < L4 + 8)
        return 0;
    if (p[MCF_ETH + 6] == MCF_ICMP6) {
        if (l4[0] == MCF_IP6_PONG && !f->probe_port && mcf_ip6_same(&from, &f->probe_to6) && mcf_get16(l4 + 4) == PROBE_ID &&
            mcf_get16(l4 + 6) == f->probe_number)
            f->probe = (mcf_probe){.state = MCF_PROBE_REPLY, .time_ns = f->now_ns - f->probe_sent, .six = 1, .from6 = from};
        if ((l4[0] == MCF_IP6_UNREACHABLE || l4[0] == MCF_IP6_EXPIRED) && n >= L4 + 8 + MCF_IP6_HEADER + 8)
            answer_probe6(f, device, l4[0] == MCF_IP6_EXPIRED ? MCF_PROBE_EXPIRED : MCF_PROBE_UNREACHABLE, l4[1], &from, l4 + 8);
        return 0;
    }
    if (p[MCF_ETH + 6] != MCF_TCP || !f->probe_port || n < L4 + 20 || !mcf_ip6_same(&from, &f->probe_to6) || mcf_get16(l4) != f->probe_port ||
        mcf_get16(l4 + 2) != probe_port(f) || mcf_get32(l4 + 8) != probe_sequence(f) + 1 || !(l4[13] & ACK) || !(l4[13] & (SYN | RST)) ||
        mcf_checksum(mcf_sum((uint32_t)(MCF_TCP + n - L4), p + MCF_IP6_SOURCE, 32 + n - L4)) != 0)
        return 0;
    const int refused = l4[13] & RST;
    f->probe = (mcf_probe){.state = refused ? MCF_PROBE_REFUSED : MCF_PROBE_REPLY, .time_ns = f->now_ns - f->probe_sent, .six = 1, .from6 = from};
    if (!refused) /* so that it does not wait for the rest */
        send_tcp6(f, device, &to, 64, probe_sequence(f) + 1, RST);
    return 1;
}

/* A packet for a device itself: it answers pings, and a test host has its traffic and forwarded ports. */
static void to_router6(mcf_fabric *f, int device, int iface, const mcf_ip6 *answer_from, uint8_t *p, size_t n)
{
    const mcf_ip6 source = mcf_ip6_at(p + MCF_IP6_SOURCE);
    const size_t l4 = MCF_ETH + MCF_IP6_HEADER;
    if (p[MCF_ETH + 6] == MCF_ICMP6 && !mcf_icmp6_right(p, n))
        return;
    /* What only this network can reach is no address for streams and forwarded ports. */
    const int traffic = is_test(f, device) && !mcf_ip6_is_local(&source) && own_address6(f, device, answer_from);
    if (traffic && mcf_relay_take(f->relay, device, p, n, l4, f->now_ns)) {
        route6(f, device, iface, p, n);
        return;
    }
    if (hear_answer6(f, device, p, n))
        return;
    if (traffic) {
        if (mcf_traffic_hear(f->traffic, device, p, n, l4, f->now_ns))
            return;
        if (p[MCF_ETH + 6] == MCF_ICMP6 && p[l4] >= MCF_IP6_UNREACHABLE && p[l4] <= MCF_IP6_EXPIRED && n >= l4 + 8 + MCF_IP6_HEADER + 8 && p[l4 + 8] >> 4 == 6)
            mcf_traffic_hear_error(f->traffic, device, p[l4], p[l4 + 1], mcf_get32(p + l4 + 4), p + l4 + 8, f->now_ns);
    }
    if (p[MCF_ETH + 6] == MCF_TCP || p[MCF_ETH + 6] == MCF_UDP) {
        send_error6(f, device, iface, MCF_IP6_UNREACHABLE, 4, 0, p, n); /* connection refused */
        return;
    }
    const mcf_route6 way = find_way6(f, device, iface, &source);
    if (p[MCF_ETH + 6] != MCF_ICMP6 || n < l4 + 8 || p[l4] != MCF_IP6_PING || way.iface < 0)
        return;
    p[l4] = MCF_IP6_PONG;
    memcpy(p + MCF_IP6_SOURCE, answer_from->b, 16);
    memcpy(p + MCF_IP6_DEST, source.b, 16);
    p[MCF_IP6_HOPS] = 64;
    mcf_icmp6_sign(p, n);
    send_on6(f, device, iface, way, p, n);
}

/* Tells a network its prefix, from which computers make their own addresses, and that
 * this router leads to the others. */
static void announce(mcf_fabric *f, int iface, const uint8_t *to_mac, const mcf_ip6 *to)
{
    const mcf_iface *i = &f->t->ifaces[iface];
    uint8_t p[MCF_ND_LARGEST];
    leave(f, iface, p, mcf_nd_announce(p, i->mac, &i->address6, i->bits6, (unsigned)network_mtu(f, iface), to_mac, to));
}

/* Neighbors and routers finding each other. */
static void hear_neighbor(mcf_fabric *f, int iface, const uint8_t *p, size_t n)
{
    const mcf_iface *i = &f->t->ifaces[iface];
    const int type = p[MCF_ETH + MCF_IP6_HEADER];
    const mcf_ip6 local = mcf_ip6_local(i->mac), source = mcf_ip6_at(p + MCF_IP6_SOURCE);
    if (!mcf_nd_right(p, n) || type == MCF_ND_ROUTER)
        return;
    const mcf_ip6 about = type == MCF_ND_ROUTER_WANTED ? source : mcf_ip6_at(p + MCF_ETH + MCF_IP6_HEADER + 8);
    const mcf_ip6 *who = type == MCF_ND_FOUND ? &about : &source;
    const uint8_t *mac = mcf_nd_mac(p, n, type == MCF_ND_FOUND ? MCF_ND_TARGET_MAC : MCF_ND_MAC);
    const int near = mcf_ip6_is_local(who) || mcf_ip6_near(who, &i->address6, i->bits6);
    if (mac && near && !mcf_ip6_same(who, &local) && !mcf_ip6_same(who, &i->address6))
        learn_neighbor6(f, iface, who, mac, type != MCF_ND_FOUND);
    if (type == MCF_ND_ROUTER_WANTED && !is_test(f, i->device)) {
        const int all = mcf_ip6_is_none(&source);
        announce(f, iface, all ? NULL : p + 6, all ? NULL : &source);
    } else if (type == MCF_ND_WANTED && (mcf_ip6_same(&about, &local) || mcf_ip6_same(&about, &i->address6))) {
        uint8_t answer[MCF_ND_LARGEST];
        leave(f, iface, answer, mcf_nd_answer(answer, i->mac, !is_test(f, i->device), &about, p + 6, &source));
    }
}

/* As let_in(). Neighbors and routers can always find each other. */
static int let_in6(mcf_fabric *f, int device, int iface, const uint8_t *p, size_t n)
{
    if (f->t->devices[device].type != MCF_ROUTER)
        return 1;
    const mcf_verdict verdict = mcf_firewall_judge(f->firewall, device, p, n, f->now);
    if (verdict == MCF_REJECT)
        send_error6(f, device, iface, MCF_IP6_UNREACHABLE, 1, 0, p, n);
    return verdict == MCF_ALLOW;
}

static void router_frame6(mcf_fabric *f, int iface, const uint8_t *frame, size_t n)
{
    const mcf_iface *i = &f->t->ifaces[iface];
    uint8_t p[MCF_ETH_MAX];
    if (!i->bits6 || n > sizeof p || !(n = mcf_ip6_check(frame, n)))
        return;
    memcpy(p, frame, n);
    const int for_me = !memcmp(frame, i->mac, 6), type = p[MCF_ETH + 6] == MCF_ICMP6 && n > MCF_ETH + MCF_IP6_HEADER ? p[MCF_ETH + MCF_IP6_HEADER] : 0;
    const mcf_ip6 local = mcf_ip6_local(i->mac), source = mcf_ip6_at(p + MCF_IP6_SOURCE), dest = mcf_ip6_at(p + MCF_IP6_DEST);
    if (source.b[0] == 0xFF)
        return;
    if (type >= MCF_ND_ROUTER_WANTED && type <= MCF_ND_REDIRECT) {
        if (type != MCF_ND_REDIRECT)
            hear_neighbor(f, iface, p, n);
        return;
    }
    if (mcf_ip6_is_none(&source) || mcf_ip6_is_none(&dest) || mcf_ip6_same(&source, &local))
        return;
    const int own = own_address6(f, i->device, &dest) || mcf_ip6_same(&dest, &local);
    const int everybody = mcf_ip6_same(&dest, &mcf_ip6_all_nodes) || (mcf_ip6_same(&dest, &mcf_ip6_all_routers) && !is_test(f, i->device));
    if (!everybody && (!for_me || dest.b[0] == 0xFF || (mcf_ip6_is_local(&dest) && !own)))
        return;
    if (!let_in6(f, i->device, iface, p, n))
        return;
    const int there = is_backbone(f, i->device) ? mcf_topology_toward6(f->t, i->device, &dest) : -1;
    if (own && there >= 0 && there != iface) { /* a gateway is in its region */
        const mcf_route6 way = {there, dest};
        if (is_small6(f, i->device, iface, way, p, n))
            send_on6(f, i->device, iface, way, p, n);
    } else if (own || everybody)
        to_router6(f, i->device, iface, everybody ? &local : &dest, p, n);
    else if (is_test(f, i->device))
        return; /* it passes nothing on */
    else if (mcf_ip6_is_local(&source))
        send_error6(f, i->device, iface, MCF_IP6_UNREACHABLE, 2, 0, p, n); /* nobody could answer it there */
    else
        route6(f, i->device, iface, p, n);
}

static void router_frame(mcf_fabric *f, int iface, const uint8_t *frame, size_t n)
{
    const mcf_iface *i = &f->t->ifaces[iface];
    uint8_t p[MCF_ETH_MAX];
    int for_me = !memcmp(frame, i->mac, 6);
    if (!i->address) /* only its VLANs have one */
        return;
    if ((!for_me && !(frame[0] & 1)) || n > sizeof p)
        return;
    if (mcf_get16(frame + 12) == MCF_TYPE_ARP) {
        if (n < 42 || memcmp(frame + 14, "\0\1\x08\0\6\4", 6) != 0)
            return;
        uint32_t sender = mcf_get32(frame + 28), target = mcf_get32(frame + 38);
        int request = mcf_get16(frame + 20) == 1;
        /* Remember everybody who speaks, so DHCP can avoid their addresses. */
        if (sender)
            learn_neighbor(f, iface, sender, frame + 22);
        if (request && target == i->address)
            send_arp(f, iface, 2, frame + 22, sender);
        return;
    }
    if (mcf_get16(frame + 12) == MCF_TYPE_IP6) {
        router_frame6(f, iface, frame, n);
        return;
    }
    if (mcf_get16(frame + 12) != MCF_TYPE_IP || !(n = check_packet(frame, n)))
        return;
    memcpy(p, frame, n);
    uint32_t source = mcf_get32(p + 26), dest = mcf_get32(p + 30);
    if (is_test(f, i->device)) {
        if (for_me && dest == i->address && source && source >> 28 != 14)
            to_router(f, i->device, iface, p, n);
    } else if (dest == 0xFFFFFFFFu || dest == (i->address | ~i->mask)) {
        if (let_in(f, i->device, iface, p, n))
            to_router(f, i->device, iface, p, n);
    } else if (!for_me || dest >> 28 == 14 || source >> 28 == 14 || source == 0 || !let_in(f, i->device, iface, p, n))
        return;
    else if (own_address(f, i->device, dest)) {
        int out = iface_toward(f, i->device, dest);
        if (is_backbone(f, i->device) && out != iface)
            send_on(f, i->device, iface, out, 0, p, n); /* a gateway is in its region */
        else
            to_router(f, i->device, iface, p, n);
    }
    else
        route(f, i->device, iface, p, n);
}

/* --- Connecting it together ----------------------------------------------------- */

/* A tagged frame at a router is for one of the interface's VLANs. */
static void tagged_frame(mcf_fabric *f, int iface, const uint8_t *frame, size_t n)
{
    const int tag = tag_of(frame, n), i = mcf_vlan_iface(f->t, iface, tag ? tag : 1);
    uint8_t *plain = i < 0 || f->t->ifaces[i].link < 0 ? NULL : change_tag(frame, &n, 0);
    if (plain) {
        if (i != iface)
            capture(f, i, plain, n);
        router_frame(f, i, plain, n);
    }
    free(plain);
}

static void arrive(mcf_fabric *f, int iface, const uint8_t *frame, size_t n)
{
    capture(f, iface, frame, n);
    switch (f->t->devices[f->t->ifaces[iface].device].type) {
    case MCF_SWITCH:
    case MCF_REGION:
        switch_frame(f, iface, frame, n);
        break;
    case MCF_ROUTER:
        if (mcf_tag_size(frame, n)) {
            tagged_frame(f, iface, frame, n);
            break;
        }
        /* fall through */
    case MCF_BACKBONE:
    case MCF_TEST:
        router_frame(f, iface, frame, n);
        break;
    case MCF_HOST:
        f->hosts[iface].frames_out++;
        f->callbacks.to_host(f->context, iface, frame, n);
        break;
    }
}

static void send_traffic(void *context, int iface, uint8_t *p, size_t n)
{
    mcf_fabric *f = context;
    const mcf_pipe *link = mcf_fabric_link(f, iface);
    if (mcf_get16(p + 12) == MCF_TYPE_IP6) {
        p[MCF_IP6_HOPS] = 65; /* routing it lowers this to the usual 64 */
        route6(f, f->t->ifaces[iface].device, iface, p, n);
        return;
    }
    if (link && n > MCF_ETH + mcf_settings_mtu(&link->settings)) { /* it was changed */
        mcf_traffic_hear_error(f->traffic, f->t->ifaces[iface].device, 3, 4, mcf_settings_mtu(&link->settings),
                               p + MCF_ETH, f->now_ns);
        return;
    }
    p[22] = 65; /* routing it lowers this to the usual 64 */
    route(f, f->t->ifaces[iface].device, iface, p, n);
}

static int find_for_traffic(void *context, const char *name, int six, mcf_ip6 *out)
{
    const uint32_t ip = six ? 0 : mcf_fabric_address(context, name);
    *out = mcf_ip6_from_ip(ip);
    return six ? mcf_fabric_address6(context, name, out) : ip != 0;
}

/* An interface by its name or that of its device. For a region it is that of its cloud, which has the address. */
static int find_iface(const mcf_topology *t, const char *name)
{
    const int region = mcf_topology_region(t, name);
    return region >= 0 ? region : mcf_topology_find(t, name);
}

uint32_t mcf_fabric_address(const mcf_fabric *f, const char *name)
{
    const mcf_topology *t = f->t;
    unsigned a, b, c, d;
    char rest;
    int i = find_iface(t, name);
    for (int k = 0; i < 0 && k < t->iface_count; k++) /* a router has several; take the first */
        if (t->ifaces[k].address && !strcmp(t->devices[t->ifaces[k].device].name, name))
            i = k;
    if (i >= 0)
        return t->ifaces[i].address ? t->ifaces[i].address : f->hosts[i].ip;
    if (sscanf(name, "%3u.%3u.%3u.%3u%c", &a, &b, &c, &d, &rest) != 4 || a > 223 || b > 255 || c > 255 || d > 255)
        return 0;
    return a << 24 | b << 16 | c << 8 | d;
}

int mcf_fabric_address6(const mcf_fabric *f, const char *name, mcf_ip6 *out)
{
    const mcf_topology *t = f->t;
    int i = find_iface(t, name);
    for (int k = 0; i < 0 && k < t->iface_count; k++)
        if (t->ifaces[k].bits6 && !strcmp(t->devices[t->ifaces[k].device].name, name))
            i = k;
    if (i < 0)
        return mcf_ip6_read(name, out) && !mcf_ip6_is_none(out) && out->b[0] != 0xFF;
    *out = t->ifaces[i].bits6 ? t->ifaces[i].address6 : f->hosts[i].ip6;
    return !mcf_ip6_is_none(out);
}

enum { MOST_IP = 8 }; /* of IPv4, so that there is room for the others */

/* All addresses of a device, for firewall rules and egress costs. A router can have several, and a host with IPv6 too. */
static int find_all(void *context, const char *name, mcf_ip6 out[MCF_RULE_ADDRESSES])
{
    const mcf_fabric *f = context;
    const mcf_topology *t = f->t;
    const int one = find_iface(t, name);
    int count = 0;
    for (int i = one < 0 ? 0 : one; i < (one < 0 ? t->iface_count : one + 1) && count < MOST_IP; i++) {
        const mcf_iface *x = &t->ifaces[i];
        /* A VM that passes on packets has only the address that it answers for. */
        const uint32_t ip = x->address ? x->address : f->hosts[i].own_ip ? f->hosts[i].own_ip : f->hosts[i].ip;
        if (ip && (one >= 0 || !strcmp(t->devices[x->device].name, name)))
            out[count++] = mcf_ip6_from_ip(ip);
    }
    for (int i = one < 0 ? 0 : one; i < (one < 0 ? t->iface_count : one + 1) && count + MCF_OWN_ADDRESSES <= MCF_RULE_ADDRESSES; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (one < 0 && strcmp(t->devices[x->device].name, name) != 0)
            continue;
        if (x->bits6) {
            out[count++] = x->address6;
            out[count++] = mcf_ip6_local(x->mac);
        }
        for (int k = 0; k < MCF_OWN_ADDRESSES && !mcf_ip6_is_none(&f->hosts[i].own6[k]); k++)
            out[count++] = f->hosts[i].own6[k];
    }
    return count;
}

mcf_relay *mcf_fabric_relay(mcf_fabric *f) { return f->relay; }
mcf_book *mcf_fabric_egress(mcf_fabric *f) { return f->egress; }
mcf_firewall *mcf_fabric_firewall(mcf_fabric *f) { return f->firewall; }

static int in_lab(void *context, const mcf_ip6 *ip)
{
    const mcf_fabric *f = context;
    uint32_t four;
    return mcf_ip6_is_ip(ip, &four) ? mcf_routing_known(f->routing, four) :
           mcf_ip6_is_local(ip) || ip->b[0] == 0xFF || mcf_routing_known6(f->routing, ip);
}

mcf_traffic *mcf_fabric_traffic(mcf_fabric *f, int64_t now)
{
    set_time(f, now); /* starting a stream sends something at once */
    return f->traffic;
}

mcf_fabric *mcf_fabric_new(const mcf_topology *t, const mcf_fabric_callbacks *callbacks,
                           void *context, uint32_t internet_dns, uint64_t seed)
{
    mcf_fabric *f = calloc(1, sizeof *f);
    if (!f)
        return NULL;
    mcf_shaper_init(&f->shaper, seed);
    f->t = t;
    f->callbacks = *callbacks;
    f->context = context;
    f->internet_dns = internet_dns;
    f->manual = t->routes;
    f->routing = mcf_routing_new(t, NULL, &f->manual);
    int six = 0;
    for (int i = 0; i < t->iface_count; i++)
        six |= t->ifaces[i].bits6 != 0;
    if (six && !(f->routing6 = mcf_routing_new6(t, NULL, &f->manual)))
        goto fail;
    f->reroute_at = INT64_MAX;
    size_t regions = (size_t)t->region_count;
    f->paths = calloc(regions * regions + 1, sizeof *f->paths);
    f->traffic = mcf_traffic_new(t, &(mcf_traffic_callbacks){send_traffic, find_for_traffic, f}, 0);
    f->egress = mcf_book_new(t, find_all, f);
    f->relay = mcf_relay_new(t, find_for_traffic, f);
    f->firewall = mcf_firewall_new(t, &(mcf_firewall_callbacks){find_all, in_lab, f});
    if (!f->paths || !f->routing || !f->traffic || !f->egress || !f->relay || !f->firewall)
        goto fail;
    for (size_t a = 0; a < regions; a++)
        for (size_t b = 0; b < regions; b++)
            f->paths[a * regions + b].settings = t->paths[a][b].settings;
    for (int i = 0; i < t->link_count; i++)
        f->links[i][0].settings = f->links[i][1].settings = t->links[i].settings;
    for (int i = 0; i < t->device_count; i++) {
        if (mcf_is_switch(t, i) && !(f->switches[i] = calloc(1, sizeof(switch_state))))
            goto fail;
        if ((mcf_is_router(t, i) || is_test(f, i)) && !(f->routers[i] = calloc(1, sizeof(router_state))))
            goto fail;
    }
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (!x->dhcp)
            continue;
        mcf_dhcp *d = f->dhcp[i] = calloc(1, sizeof *d);
        if (!d)
            goto fail;
        d->server = x->address;
        d->mask = x->mask;
        d->first = x->first;
        d->last = x->last;
        mcf_route way;
        d->give_dns = find_exit(f, x->device, x->address, &way) >= 0;
        /* The route to the internet may be set later. Until then, this router answers that it does not serve names. */
        for (int k = 0; t->routing == MCF_MANUAL && t->devices[x->device].type == MCF_ROUTER && k < t->iface_count; k++)
            d->give_dns |= t->ifaces[k].nat && t->devices[t->ifaces[k].device].type == MCF_ROUTER;
        d->taken = address_taken;
        d->context = f;
    }
    return f;
fail:
    mcf_fabric_free(f);
    return NULL;
}

void mcf_fabric_free(mcf_fabric *f)
{
    if (!f)
        return;
    free(f->changes);
    for (int i = 0; i < f->t->device_count; i++) {
        free(f->switches[i]);
        for (int k = 0; f->routers[i] && k < NEIGHBORS; k++)
            drop_waiting(&f->routers[i]->neighbors[k]);
        free(f->routers[i]);
    }
    for (int i = 0; i < f->t->iface_count; i++)
        free(f->dhcp[i]);
    for (int i = 0; i < ASSEMBLIES; i++)
        free(f->assemblies[i]);
    mcf_shaper_free(&f->shaper);
    mcf_traffic_free(f->traffic);
    mcf_book_free(f->egress);
    mcf_relay_free(f->relay);
    mcf_firewall_free(f->firewall);
    mcf_routing_free(f->routing);
    mcf_routing_free(f->routing6);
    free(f->paths);
    free(f);
}

/* Whether this address would be that of a host on the network of 'iface', and nobody else has it. */
static int could_have6(const mcf_fabric *f, int iface, const mcf_ip6 *ip)
{
    const mcf_topology *t = f->t;
    int near = mcf_ip6_is_local(ip);
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (x->lan != t->ifaces[iface].lan || i == iface)
            continue;
        if (x->bits6) {
            const mcf_ip6 local = mcf_ip6_local(x->mac);
            if (mcf_ip6_same(&x->address6, ip) || mcf_ip6_same(&local, ip))
                return 0;
            near |= mcf_ip6_near(&x->address6, ip, x->bits6);
        }
        for (int k = 0; k < MCF_OWN_ADDRESSES; k++)
            if (mcf_ip6_same(&f->hosts[i].own6[k], ip))
                return 0;
    }
    return near;
}

/* Learns the IPv6 addresses of a host, so that firewall rules and egress costs with its name can find them. Before it uses one,
 * it asks whether somebody else has it (RFC 4862), so even its first packet from there is known. */
static void learn_own6(mcf_fabric *f, int iface, const uint8_t *frame, size_t n)
{
    mcf_ip6 *own = f->hosts[iface].own6, ip = mcf_ip6_at(frame + MCF_IP6_SOURCE);
    if (mcf_ip6_is_none(&ip) && n >= MCF_ETH + MCF_IP6_HEADER + 24 && frame[MCF_ETH + 6] == MCF_ICMP6 && frame[MCF_ETH + MCF_IP6_HEADER] == MCF_ND_WANTED)
        ip = mcf_ip6_at(frame + MCF_ETH + MCF_IP6_HEADER + 8);
    if (mcf_ip6_is_none(&ip) || ip.b[0] == 0xFF || mcf_ip6_same(&own[0], &ip))
        return;
    int at = 0;
    while (at < MCF_OWN_ADDRESSES - 1 && !mcf_ip6_same(&own[at], &ip))
        at++;
    const int fresh = !mcf_ip6_same(&own[at], &ip);
    if (fresh && !could_have6(f, iface, &ip)) /* it passes on what others send */
        return;
    memmove(own + 1, own, (size_t)at * sizeof *own);
    own[0] = ip;
    if (fresh) {
        mcf_book_refresh(f->egress);
        mcf_firewall_refresh(f->firewall);
    }
}

void mcf_fabric_from_host(mcf_fabric *f, int iface, const uint8_t *frame, size_t n, int64_t now)
{
    mcf_host_status *h = &f->hosts[iface];
    set_time(f, now);
    if (n < MCF_ETH)
        return;
    h->frames_in++;
    if (n > MCF_ETH_MAX + mcf_tag_size(frame, n)) { /* its MTU was set higher than any here */
        mcf_pipe *pipe = mcf_fabric_link(f, iface);
        if (pipe)
            pipe->dropped++;
        return;
    }
    if (!(frame[6] & 1)) {
        if (memcmp(h->mac, frame + 6, 6) != 0) {
            h->ip = 0;
            memset(&h->ip6, 0, sizeof h->ip6);
            memset(h->own6, 0, sizeof h->own6);
        }
        memcpy(h->mac, frame + 6, 6);
        h->has_mac = 1;
    }
    uint32_t ip = 0;
    if (mcf_get16(frame + 12) == MCF_TYPE_ARP && n >= 42)
        ip = mcf_get32(frame + 28);
    const uint32_t was = h->own_ip ? h->own_ip : h->ip;
    if (ip) {
        h->own_ip = ip;
        memcpy(h->own_mac, frame + 22, 6);
    }
    if (mcf_get16(frame + 12) == MCF_TYPE_IP && n >= MCF_ETH + MCF_IP_HEADER)
        ip = mcf_get32(frame + 26);
    if (ip)
        h->ip = ip;
    if ((h->own_ip ? h->own_ip : h->ip) != was) {
        mcf_book_refresh(f->egress);
        mcf_firewall_refresh(f->firewall);
    }
    /* It asks from its own addresses only, and answers for them. */
    if (mcf_get16(frame + 12) == MCF_TYPE_IP6 && mcf_ip6_check(frame, n) && frame[MCF_ETH + 6] == MCF_ICMP6) {
        const int type = n > MCF_ETH + MCF_IP6_HEADER ? frame[MCF_ETH + MCF_IP6_HEADER] : 0;
        const mcf_ip6 own = type == MCF_ND_WANTED ? mcf_ip6_at(frame + MCF_IP6_SOURCE) :
                            type == MCF_ND_FOUND && n >= MCF_ETH + MCF_IP6_HEADER + 24 ? mcf_ip6_at(frame + MCF_ETH + MCF_IP6_HEADER + 8) : (mcf_ip6){{0}};
        if (!mcf_ip6_is_none(&own) && !mcf_ip6_is_local(&own) && own.b[0] != 0xFF)
            h->ip6 = own;
    }
    if (mcf_get16(frame + 12) == MCF_TYPE_IP6 && mcf_ip6_check(frame, n))
        learn_own6(f, iface, frame, n);
    leave(f, iface, frame, n);
}

void mcf_fabric_from_internet(mcf_fabric *f, int device, const uint8_t *frame, size_t n, int64_t now)
{
    uint8_t p[MCF_ETH_MAX];
    set_time(f, now);
    if (n > sizeof p || !(n = check_packet(frame, n)))
        return;
    memcpy(p, frame, n);
    /* DNS answers must come from the address that was asked: the router's. */
    uint32_t dest = mcf_get32(p + 30);
    size_t l4 = MCF_ETH + (size_t)(p[14] & 15) * 4;
    int out;
    if (mcf_get32(p + 26) == f->internet_dns && n >= l4 + 4) {
        const dns_client *c = find_dns_client(f, dest, mcf_get16(p + l4 + 2));
        out = c->ip == dest && c->port == mcf_get16(p + l4 + 2) ? c->iface : iface_toward(f, device, dest);
        if (out >= 0) {
            rewrite_address(p, n, 26, f->t->ifaces[out].address);
            device = f->t->ifaces[out].device;
        }
    }
    if (!let_in(f, device, -1, p, n))
        return;
    out = iface_toward(f, device, dest);
    if (out >= 0 && own_address(f, device, dest)) /* it answers the router's own ping */
        to_router(f, device, out, p, n);
    else
        route(f, device, -1, p, n);
}

int64_t mcf_fabric_next(const mcf_fabric *f)
{
    int64_t frame = mcf_shaper_next(&f->shaper), traffic = mcf_traffic_next(f->traffic);
    if (f->reroute_at < frame)
        frame = f->reroute_at;
    return frame < traffic ? frame : traffic;
}

/* --- Failures --------------------------------------------------------------- */

/* Each change is noticed as long after it as reroute= says, whatever else changes meanwhile. */
static void reroute(mcf_fabric *f)
{
    const int64_t at = f->reroute_at;
    int known = 0;
    for (; known < f->change_count && f->changes[known].at <= at; known++)
        f->noticed[f->changes[known].link] = f->changes[known].cut;
    f->change_count -= known;
    if (known && f->change_count)
        memmove(f->changes, f->changes + known, (size_t)f->change_count * sizeof *f->changes);
    f->reroute_at = f->change_count ? f->changes[0].at : INT64_MAX;
    mcf_routing *now = mcf_routing_new(f->t, f->noticed, &f->manual), *now6 = f->routing6 ? mcf_routing_new6(f->t, f->noticed, &f->manual) : NULL;
    if (!now || (f->routing6 && !now6)) { /* no memory: the ways stay as they are */
        mcf_routing_free(now);
        mcf_routing_free(now6);
        return;
    }
    mcf_routing_free(f->routing);
    mcf_routing_free(f->routing6);
    f->routing = now;
    f->routing6 = now6;
    if (f->t->routing == MCF_MANUAL) /* they only noticed which of their links are cut */
        return;
    f->rerouted_at = at;
    f->reroutes++;
}

static void notice_later(mcf_fabric *f, int link, int64_t at)
{
    if (f->change_count == f->change_room) {
        const int room = f->change_room ? f->change_room * 2 : 16;
        change *more = realloc(f->changes, (size_t)room * sizeof *more);
        if (more) {
            f->changes = more;
            f->change_room = room;
        }
    }
    if (f->change_count < f->change_room)
        f->changes[f->change_count++] = (change){at, link, f->cut[link]};
    else
        f->noticed[link] = f->cut[link]; /* no memory: with the next change that is noticed */
    if (f->reroute_at == INT64_MAX)
        f->reroute_at = at;
}

void mcf_fabric_cut(mcf_fabric *f, int64_t now)
{
    set_time(f, now);
    for (int i = 0; i < f->t->link_count; i++) {
        const uint8_t cut = f->links[i][0].down || f->links[i][1].down;
        if (cut == f->cut[i])
            continue;
        f->cut[i] = cut;
        if (f->t->reroute_ms >= 0)
            notice_later(f, i, now + (int64_t)f->t->reroute_ms * 1000000);
    }
}

void mcf_fabric_settle(mcf_fabric *f, int64_t now)
{
    set_time(f, now);
    if (f->reroute_at == INT64_MAX)
        return;
    f->change_count = 0;
    memcpy(f->noticed, f->cut, sizeof f->noticed);
    f->reroute_at = now;
    reroute(f);
}

int mcf_fabric_switched_on(const mcf_fabric *f, int device) { return !f->off[device]; }

/* A region is off together with its cloud. */
int mcf_fabric_is_on(const mcf_fabric *f, int device)
{
    if (f->off[device])
        return 0;
    for (int i = 0; f->t->devices[device].type == MCF_REGION && i < f->t->iface_count; i++)
        if (f->t->ifaces[i].device == device && is_gateway(f, i))
            return !f->off[f->t->ifaces[mcf_topology_peer(f->t, i)].device];
    return 1;
}

void mcf_fabric_power(mcf_fabric *f, int device, int on, int64_t now)
{
    f->off[device] = !on;
    memset(f->announce_at, 0, sizeof f->announce_at); /* those that are on again say so soon */
    for (int d = 0; d < f->t->device_count; d++)
        if (!mcf_fabric_is_on(f, d))
            mcf_fabric_forget(f, d);
    for (int i = 0; i < f->t->link_count; i++) {
        const int off = !mcf_fabric_is_on(f, f->t->ifaces[f->t->links[i].a].device) ||
                        !mcf_fabric_is_on(f, f->t->ifaces[f->t->links[i].b].device);
        for (int k = 0; k < 2; k++)
            f->links[i][k].down = (f->links[i][k].down & ~MCF_OFF) | (off ? MCF_OFF : 0);
    }
    mcf_fabric_cut(f, now);
}

int mcf_fabric_rerouted(const mcf_fabric *f, int64_t *when)
{
    *when = f->rerouted_at;
    return f->reroutes;
}

void mcf_fabric_run(mcf_fabric *f, int64_t now)
{
    while (mcf_fabric_next(f) <= now) {
        int64_t next = mcf_traffic_next(f->traffic);
        if (f->reroute_at <= now && f->reroute_at <= next && f->reroute_at <= mcf_shaper_next(&f->shaper)) {
            reroute(f);
            continue;
        }
        if (next < mcf_shaper_next(&f->shaper)) {
            set_time(f, mcf_traffic_time(f->traffic, now));
            mcf_traffic_run(f->traffic, f->now_ns);
            continue;
        }
        mcf_shaped_frame *s = mcf_shaper_pop(&f->shaper, next < now ? next : now);
        if (!s)
            continue; /* its link was cut */
        /* Continue from when it was due, so that being late does not add up
         * along a path of several links. */
        set_time(f, s->due);
        if (s->target >= 0)
            arrive(f, s->target, s->data, s->length);
        else
            reach_region(f, -1 - s->target, s->data, s->length);
        free(s);
    }
}

void mcf_fabric_capture(mcf_fabric *f, int iface, int on) { f->capturing[iface] = on != 0; }

void mcf_fabric_tick(mcf_fabric *f, int64_t now_ns)
{
    set_time(f, now_ns);
    int64_t now = f->now;
    mcf_traffic_tick(f->traffic, now_ns);
    mcf_relay_tick(f->relay, now_ns);
    for (int i = 0; f->routing6 && i < f->t->iface_count; i++) {
        const mcf_iface *x = &f->t->ifaces[i];
        if (x->bits6 && x->link >= 0 && !is_test(f, x->device) && now >= f->announce_at[i] && mcf_fabric_is_on(f, x->device)) {
            f->announce_at[i] = now + ANNOUNCE_MS;
            announce(f, i, NULL, NULL);
        }
    }
    for (int d = 0; d < f->t->device_count; d++) {
        router_state *r = f->routers[d];
        for (int i = 0; r && i < NEIGHBORS; i++) {
            neighbor *e = &r->neighbors[i];
            if (!e->used || e->known || now - e->time < ARP_RETRY_MS)
                continue;
            if (e->tries < ARP_TRIES) {
                e->tries++;
                e->time = now;
                const mcf_ip6 ip = e->ip; /* the answer can change the table */
                ask_for(f, e->iface, &ip);
                continue;
            }
            /* Nobody answered: report "host unreachable" and forget it. */
            uint8_t *packets[WAITING];
            size_t lengths[WAITING];
            int count = e->waiting, iface = e->iface;
            memcpy(packets, e->packets, sizeof packets);
            memcpy(lengths, e->lengths, sizeof lengths);
            e->waiting = 0;
            e->used = 0;
            for (int k = 0; k < count; k++) {
                if (mcf_get16(packets[k] + 12) == MCF_TYPE_IP6)
                    send_error6(f, d, iface, MCF_IP6_UNREACHABLE, 3, 0, packets[k], lengths[k]);
                else
                    send_error(f, d, iface, 3, 1, packets[k], lengths[k]);
                free(packets[k]);
            }
        }
    }
}

/* The interface whose address a device uses to reach another: the one that
 * leads there, or any if there is no way or it is the internet's. */
static int source_iface(const mcf_fabric *f, int device, uint32_t dest)
{
    mcf_route way = mcf_routing_find(f->routing, device, dest);
    if (way.iface < 0 && !is_test(f, device))
        mcf_routing_exit(f->routing, device, &way);
    for (int i = 0; way.iface < 0 && i < f->t->iface_count; i++)
        if (f->t->ifaces[i].device == device && f->t->ifaces[i].address)
            way.iface = i;
    return way.iface;
}

void mcf_fabric_probe(mcf_fabric *f, int device, uint32_t dest, int ttl, int port, int64_t now)
{
    uint8_t p[MCF_ETH + MCF_IP_HEADER + 8 + PROBE_DATA] = {0}, *icmp = p + MCF_ETH + MCF_IP_HEADER;
    int iface = source_iface(f, device, dest);
    set_time(f, now);
    f->probe_device = device;
    f->probe_port = port;
    f->probe = (mcf_probe){.state = MCF_PROBE_WAITING};
    f->probe_to = dest;
    f->probe_number++;
    f->probe_sent = now;
    if (iface < 0) { /* it has no address at all */
        f->probe = (mcf_probe){.state = MCF_PROBE_UNREACHABLE};
        return;
    }
    const mcf_iface *x = &f->t->ifaces[iface];
    if (own_address(f, device, dest)) {
        f->probe = (mcf_probe){.state = port ? MCF_PROBE_REFUSED : MCF_PROBE_REPLY, .from = dest};
        return;
    }
    if (port) {
        send_tcp(f, x->device, iface, x->address, ttl, probe_sequence(f), SYN);
        return;
    }
    icmp[0] = 8;
    mcf_put16(icmp + 4, PROBE_ID);
    mcf_put16(icmp + 6, f->probe_number);
    mcf_put16(icmp + 2, mcf_checksum(mcf_sum(0, icmp, 8 + PROBE_DATA)));
    mcf_ip_header(p, broadcast, x->mac, MCF_ICMP, x->address, dest, 8 + PROBE_DATA);
    p[22] = (uint8_t)(ttl + 1); /* routing it lowers this, and corrects the checksum */
    mcf_firewall_sent(f->firewall, device, p, sizeof p, f->now);
    route(f, x->device, iface, p, sizeof p);
}

void mcf_fabric_probe6(mcf_fabric *f, int device, const mcf_ip6 *dest, int ttl, int port, int64_t now)
{
    uint8_t p[MCF_ETH + MCF_IP6_HEADER + 8 + PROBE_DATA] = {0}, *icmp = p + MCF_ETH + MCF_IP6_HEADER;
    int iface = f->routing6 ? mcf_routing_find6(f->routing6, device, dest).iface : -1;
    for (int i = 0; iface < 0 && i < f->t->iface_count; i++)
        if (f->t->ifaces[i].device == device && f->t->ifaces[i].bits6)
            iface = i;
    set_time(f, now);
    f->probe_device = device;
    f->probe_port = port;
    f->probe = (mcf_probe){.state = iface < 0 ? MCF_PROBE_UNREACHABLE : MCF_PROBE_WAITING, .six = 1};
    f->probe_to6 = *dest;
    f->probe_number++;
    f->probe_sent = now;
    if (iface < 0) /* it has no address at all */
        return;
    const mcf_ip6 *source = &f->t->ifaces[iface].address6;
    if (own_address6(f, device, dest)) {
        f->probe = (mcf_probe){.state = port ? MCF_PROBE_REFUSED : MCF_PROBE_REPLY, .six = 1, .from6 = *dest};
        return;
    }
    if (port) {
        send_tcp6(f, device, source, ttl, probe_sequence(f), SYN);
        return;
    }
    icmp[0] = MCF_IP6_PING;
    mcf_put16(icmp + 4, PROBE_ID);
    mcf_put16(icmp + 6, f->probe_number);
    mcf_ip6_wrap(p, broadcast, broadcast, MCF_ICMP6, source, dest, 8 + PROBE_DATA);
    mcf_icmp6_sign(p, sizeof p);
    p[MCF_IP6_HOPS] = (uint8_t)(ttl + 1); /* routing it lowers this */
    mcf_firewall_sent(f->firewall, device, p, sizeof p, f->now);
    route6(f, device, -1, p, sizeof p);
}

mcf_probe mcf_fabric_probe_result(const mcf_fabric *f) { return f->probe; }

void mcf_fabric_unplugged(mcf_fabric *f, int iface)
{
    f->hosts[iface].has_mac = 0;
    f->hosts[iface].ip = f->hosts[iface].own_ip = 0;
    memset(&f->hosts[iface].ip6, 0, sizeof f->hosts[iface].ip6);
    memset(f->hosts[iface].own6, 0, sizeof f->hosts[iface].own6);
}

/* The interface of a router, test host or region whose network has this address,
 * among those connected to 'iface', or -1. */
static int around(const mcf_fabric *f, int iface, uint32_t ip)
{
    for (int i = 0; ip && i < f->t->iface_count; i++) {
        const mcf_iface *x = &f->t->ifaces[i];
        if (x->address && x->lan == f->t->ifaces[iface].lan && !((x->address ^ ip) & x->mask))
            return i;
    }
    return -1;
}

static int is_spare(const mcf_fabric *f, int iface, uint32_t ip, int leased_too)
{
    const mcf_topology *t = f->t;
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (x->lan != t->ifaces[iface].lan)
            continue;
        if (x->address == ip || x->gateway == ip || f->hosts[i].ip == ip || f->hosts[i].own_ip == ip ||
            (x->dhcp && !leased_too && ip >= x->first && ip <= x->last))
            return 0;
    }
    for (int i = 0; i < t->reservation_count; i++)
        if (t->reservations[i].address == ip)
            return 0;
    return 1;
}

int mcf_fabric_neighborhood(const mcf_fabric *f, int iface, uint32_t *ip, uint32_t *mask,
                            uint32_t *spare)
{
    const mcf_host_status *h = &f->hosts[iface];
    int i = around(f, iface, h->own_ip);
    *ip = i >= 0 || !h->ip ? h->own_ip : h->ip;
    if (i < 0)
        i = around(f, iface, *ip);
    if (i < 0 && h->own_ip)
        *ip = h->own_ip;
    if (!*ip)
        return 0;
    *mask = i >= 0 ? f->t->ifaces[i].mask : 0xFFFFFF00u; /* the usual size */
    if (*spare && !((*spare ^ *ip) & *mask) && is_spare(f, iface, *spare, 1))
        return 1;
    /* From the top, where people seldom put anything but a router. */
    for (int leased_too = 0; leased_too < 2; leased_too++)
        for (uint32_t a = (*ip | ~*mask) - 1; a > (*ip & *mask); a--)
            if (is_spare(f, iface, a, leased_too)) {
                *spare = a;
                return 1;
            }
    return 0;
}

mcf_host_status mcf_fabric_host_status(const mcf_fabric *f, int iface) { return f->hosts[iface]; }

static int compare_learned(const void *a, const void *b)
{
    const mcf_learned *x = a, *y = b;
    if (x->iface != y->iface)
        return x->iface < y->iface ? -1 : 1;
    if (x->vlan != y->vlan)
        return x->vlan < y->vlan ? -1 : 1;
    const int order = memcmp(x->ip.b, y->ip.b, 16);
    return order ? order : memcmp(x->mac, y->mac, 6);
}

int mcf_fabric_learned(const mcf_fabric *f, int device, mcf_learned out[MCF_MAX_LEARNED])
{
    const switch_state *s = f->switches[device];
    const router_state *r = f->routers[device];
    int count = 0;
    for (int i = 0; s && i < MAC_SETS * MAC_WAYS; i++) {
        const mac_entry *e = &s->entries[i / MAC_WAYS][i % MAC_WAYS];
        if (!e->seen || f->now - e->seen >= MAC_AGE_MS)
            continue;
        mcf_learned *x = &out[count++];
        *x = (mcf_learned){.iface = e->port, .known = 1, .vlan = e->vlan, .age_ms = f->now - e->seen};
        memcpy(x->mac, e->mac, 6);
    }
    for (int i = 0; r && i < NEIGHBORS; i++) {
        const neighbor *e = &r->neighbors[i];
        if (!e->used)
            continue;
        mcf_learned *x = &out[count++];
        *x = (mcf_learned){.iface = e->iface, .ip = e->ip, .known = e->known, .age_ms = f->now - e->time};
        if (e->known)
            memcpy(x->mac, e->mac, 6);
    }
    qsort(out, (size_t)count, sizeof *out, compare_learned);
    return count;
}

void mcf_fabric_forget(mcf_fabric *f, int device)
{
    if (f->switches[device])
        memset(f->switches[device], 0, sizeof *f->switches[device]);
    for (int i = 0; f->routers[device] && i < NEIGHBORS; i++) {
        drop_waiting(&f->routers[device]->neighbors[i]);
        f->routers[device]->neighbors[i].used = 0;
    }
}

int mcf_fabric_routes(const mcf_fabric *f, int device, mcf_route_entry *out)
{
    const int count = mcf_routing_list(f->routing, device, out);
    return count + (f->routing6 ? mcf_routing_list6(f->routing6, device, out + count) : 0);
}

const mcf_manual_routes *mcf_fabric_manual(const mcf_fabric *f) { return &f->manual; }

static mcf_manual_route *find_manual(mcf_fabric *f, const mcf_manual_route *like)
{
    for (int i = 0; i < f->manual.count; i++)
        if (mcf_route_same(&f->manual.list[i], like))
            return &f->manual.list[i];
    return NULL;
}

const char *mcf_fabric_add_route(mcf_fabric *f, const mcf_manual_route *r)
{
    mcf_manual_route *old = find_manual(f, r);
    if (!old && f->manual.count == MCF_MAX_ROUTES)
        return "there are too many routes";
    *(old ? old : &f->manual.list[f->manual.count++]) = *r;
    return NULL;
}

const char *mcf_fabric_remove_route(mcf_fabric *f, const mcf_manual_route *r)
{
    mcf_manual_route *old = find_manual(f, r);
    if (!old)
        return "this router has no route to that network that was set by hand";
    const int at = (int)(old - f->manual.list);
    memmove(old, old + 1, (size_t)(--f->manual.count - at) * sizeof *old);
    return NULL;
}
