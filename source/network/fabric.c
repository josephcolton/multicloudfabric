/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/fabric.h"

#include <stdlib.h>
#include <string.h>

#include "network/dhcp.h"
#include "network/packet.h"

enum {
    MAC_SETS = 256, MAC_WAYS = 4, MAC_AGE_MS = 300000,
    NEIGHBORS = 256, WAITING = 8, NEIGHBOR_AGE_MS = 60000, ARP_RETRY_MS = 1000, ARP_TRIES = 3,
    ERRORS_PER_SECOND = 100
};

typedef struct { uint8_t mac[6]; int port; int64_t seen; } mac_entry;
typedef struct { mac_entry entries[MAC_SETS][MAC_WAYS]; } switch_state;

/* An address on one of a router's networks, and packets waiting for its MAC. */
typedef struct {
    int used, known, iface, tries, waiting;
    uint32_t ip;
    uint8_t mac[6];
    int64_t time; /* last confirmed, or last asked */
    size_t lengths[WAITING];
    uint8_t *packets[WAITING];
} neighbor;

typedef struct {
    int nat;
    neighbor neighbors[NEIGHBORS];
    int errors;
    int64_t error_second;
} router_state;

struct mcf_fabric {
    const mcf_topology *t;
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
    return link < 0 ? NULL : &f->links[link][f->t->links[link].b == from];
}

mcf_pipe *mcf_fabric_path(mcf_fabric *f, int from, int to)
{
    return &f->paths[f->t->ifaces[from].region * f->t->region_count + f->t->ifaces[to].region];
}

/* Sends a frame out of an interface, along its link to the other end. */
static void leave(mcf_fabric *f, int iface, const uint8_t *frame, size_t n)
{
    mcf_pipe *pipe = mcf_fabric_link(f, iface);
    int peer = mcf_topology_peer(f->t, iface);
    capture(f, iface, frame, n);
    if (pipe && mcf_shaper_push(&f->shaper, pipe, peer, frame, n, f->now_ns))
        arrive(f, peer, frame, n);
}

/* --- Switch ---------------------------------------------------------------- */

static mac_entry *mac_set(switch_state *s, const uint8_t *mac)
{
    return s->entries[(mac[3] * 31u + mac[4] * 7u + mac[5]) % MAC_SETS];
}

static void switch_frame(mcf_fabric *f, int port, const uint8_t *frame, size_t n)
{
    int device = f->t->ifaces[port].device;
    switch_state *s = f->switches[device];
    if (!(frame[6] & 1)) { /* learn where the sender is */
        mac_entry *set = mac_set(s, frame + 6), *slot = set;
        for (int i = 0; i < MAC_WAYS; i++) {
            if (set[i].seen && !memcmp(set[i].mac, frame + 6, 6)) {
                slot = &set[i];
                break;
            }
            if (set[i].seen < slot->seen)
                slot = &set[i];
        }
        memcpy(slot->mac, frame + 6, 6);
        slot->port = port;
        slot->seen = f->now;
    }
    if (!(frame[0] & 1)) {
        mac_entry *set = mac_set(s, frame);
        for (int i = 0; i < MAC_WAYS; i++)
            if (set[i].seen && f->now - set[i].seen < MAC_AGE_MS && !memcmp(set[i].mac, frame, 6)) {
                if (set[i].port != port)
                    leave(f, set[i].port, frame, n);
                return;
            }
    }
    for (int i = 0; i < f->t->iface_count; i++)
        if (f->t->ifaces[i].device == device && i != port)
            leave(f, i, frame, n);
}

/* --- Router: neighbors ----------------------------------------------------- */

static void drop_waiting(neighbor *e)
{
    for (int i = 0; i < e->waiting; i++)
        free(e->packets[i]);
    e->waiting = 0;
}

static neighbor *find_neighbor(router_state *r, int iface, uint32_t ip)
{
    for (int i = 0; i < NEIGHBORS; i++) {
        neighbor *e = &r->neighbors[i];
        if (e->used && e->ip == ip && e->iface == iface)
            return e;
    }
    return NULL;
}

static neighbor *add_neighbor(router_state *r, int iface, uint32_t ip)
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
    slot->ip = ip;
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

/* Fills in the Ethernet addresses and sends, asking for the MAC if needed. */
static void send_to_neighbor(mcf_fabric *f, int iface, uint32_t ip, uint8_t *packet, size_t n)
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
            send_arp(f, iface, 1, broadcast, ip);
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
        send_arp(f, iface, 1, broadcast, ip);
    }
}

static void learn_neighbor(mcf_fabric *f, int iface, uint32_t ip, const uint8_t *mac, int create)
{
    const mcf_iface *i = &f->t->ifaces[iface];
    router_state *r = f->routers[i->device];
    if (((ip ^ i->address) & i->mask) || ip == i->address || mac[0] & 1)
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

/* Sends a packet from one region of a backbone to another. */
static void cross_backbone(mcf_fabric *f, int from, int to, uint8_t *p, size_t n)
{
    /* Targets below zero are regions; the others are the far ends of links. */
    if (mcf_shaper_push(&f->shaper, mcf_fabric_path(f, from, to), -1 - to, p, n, f->now_ns))
        reach_region(f, to, p, n);
}

/* --- Router: packets --------------------------------------------------------- */

static void route(mcf_fabric *f, int device, int from, uint8_t *p, size_t n);

/* Which of the router's interfaces is on the network with this address? */
static int iface_toward(const mcf_fabric *f, int device, uint32_t ip)
{
    for (int i = 0; i < f->t->iface_count; i++) {
        const mcf_iface *x = &f->t->ifaces[i];
        if (x->device == device && x->address && !((x->address ^ ip) & x->mask))
            return i;
    }
    return -1;
}

static int own_address(const mcf_fabric *f, int device, uint32_t ip)
{
    int i = iface_toward(f, device, ip);
    return i >= 0 && f->t->ifaces[i].address == ip;
}

static int is_backbone(const mcf_fabric *f, int device)
{
    return f->t->devices[device].type == MCF_BACKBONE;
}

/* Tells the sender of p why it could not be delivered. 'at' is the interface
 * where that was noticed, which matters only on a backbone, or -1. */
static void send_error(mcf_fabric *f, int device, int at, uint8_t type, uint8_t code, const uint8_t *p,
                       size_t n)
{
    router_state *r = f->routers[device];
    uint32_t source = mcf_get32(p + 26), dest = mcf_get32(p + 30);
    size_t header = (size_t)(p[14] & 15) * 4;
    int out = iface_toward(f, device, source);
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
        send_to_neighbor(f, out, source, e, n);
}

static int address_taken(void *context, uint32_t ip, const uint8_t mac[6])
{
    mcf_fabric *f = context;
    for (int d = 0; d < f->t->device_count; d++) {
        if (!f->routers[d])
            continue;
        for (int i = 0; i < NEIGHBORS; i++) {
            const neighbor *e = &f->routers[d]->neighbors[i];
            if (e->used && e->known && e->ip == ip && f->now - e->time < 2 * NEIGHBOR_AGE_MS &&
                memcmp(e->mac, mac, 6) != 0)
                return 1;
        }
    }
    return 0;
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

/* May this address use the internet? Only lab machines may, since replies must
 * find them again. On a backbone, each region has its own setting. */
static int has_nat(const mcf_fabric *f, int device, uint32_t source)
{
    int i = iface_toward(f, device, source);
    return i >= 0 && (is_backbone(f, device) ? f->t->ifaces[i].nat : f->routers[device]->nat);
}

/* A packet addressed to the router itself. */
static void to_router(mcf_fabric *f, int device, int iface, uint8_t *p, size_t n)
{
    size_t l4 = MCF_ETH + (size_t)(p[14] & 15) * 4;
    uint32_t source = mcf_get32(p + 26), dest = mcf_get32(p + 30);
    int fragment = mcf_get16(p + 20) & 0x3FFF;
    if (p[23] == MCF_ICMP) {
        if (fragment || n < l4 + 8 || p[l4] != 8 ||
            mcf_checksum(mcf_sum(0, p + l4, n - l4)) != 0)
            return;
        p[l4] = 0; /* echo request becomes echo reply */
        mcf_put16(p + l4 + 2, 0);
        mcf_put16(p + l4 + 2, mcf_checksum(mcf_sum(0, p + l4, n - l4)));
        mcf_put32(p + 26, dest);
        mcf_put32(p + 30, source);
        p[22] = 65; /* routing it lowers this to the usual 64 */
        route(f, device, iface, p, n);
        return;
    }
    if (n >= l4 + 8 && !fragment && (p[23] == MCF_UDP || p[23] == MCF_TCP)) {
        uint16_t port = mcf_get16(p + l4 + 2);
        if (p[23] == MCF_UDP && port == 67 && f->dhcp[iface] &&
            (!source || iface_toward(f, device, source) == iface)) {
            size_t length = mcf_get16(p + l4 + 4);
            if (length >= 8 && l4 + length <= n)
                handle_dhcp(f, iface, p + l4 + 8, length - 8);
            return;
        }
        if (port == 53 && has_nat(f, device, source) && dest == f->t->ifaces[iface].address &&
            (!is_backbone(f, device) || iface_toward(f, device, source) == iface)) {
            rewrite_address(p, n, 30, f->internet_dns);
            f->callbacks.to_internet(f->context, device, p, n);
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
    int out = iface_toward(f, device, dest);
    if (out < 0) {
        if (from < 0 || !has_nat(f, device, source))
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
    if (out < 0)
        f->callbacks.to_internet(f->context, device, p, n);
    else if (is_backbone(f, device) && from >= 0 && from != out)
        cross_backbone(f, from, out, p, n);
    else
        send_to_neighbor(f, out, dest, p, n);
}

/* A packet has crossed the backbone to a region. */
static void reach_region(mcf_fabric *f, int iface, uint8_t *p, size_t n)
{
    int device = f->t->ifaces[iface].device;
    if (own_address(f, device, mcf_get32(p + 30)))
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

static void router_frame(mcf_fabric *f, int iface, const uint8_t *frame, size_t n)
{
    const mcf_iface *i = &f->t->ifaces[iface];
    uint8_t p[MCF_ETH_MAX];
    int for_me = !memcmp(frame, i->mac, 6);
    if ((!for_me && !(frame[0] & 1)) || n > sizeof p)
        return;
    if (mcf_get16(frame + 12) == MCF_TYPE_ARP) {
        if (n < 42 || memcmp(frame + 14, "\0\1\x08\0\6\4", 6) != 0)
            return;
        uint32_t sender = mcf_get32(frame + 28), target = mcf_get32(frame + 38);
        int request = mcf_get16(frame + 20) == 1;
        /* Remember everybody who speaks, so DHCP can avoid their addresses. */
        if (sender)
            learn_neighbor(f, iface, sender, frame + 22, 1);
        if (request && target == i->address)
            send_arp(f, iface, 2, frame + 22, sender);
        return;
    }
    if (mcf_get16(frame + 12) != MCF_TYPE_IP || !(n = check_packet(frame, n)))
        return;
    memcpy(p, frame, n);
    uint32_t source = mcf_get32(p + 26), dest = mcf_get32(p + 30);
    if (dest == 0xFFFFFFFFu || dest == (i->address | ~i->mask))
        to_router(f, i->device, iface, p, n);
    else if (!for_me || dest >> 28 == 14 || source >> 28 == 14 || source == 0)
        return;
    else if (own_address(f, i->device, dest)) {
        int out = iface_toward(f, i->device, dest);
        if (is_backbone(f, i->device) && out != iface)
            cross_backbone(f, iface, out, p, n); /* a gateway is in its region */
        else
            to_router(f, i->device, iface, p, n);
    }
    else
        route(f, i->device, iface, p, n);
}

/* --- Connecting it together ----------------------------------------------------- */

static void arrive(mcf_fabric *f, int iface, const uint8_t *frame, size_t n)
{
    capture(f, iface, frame, n);
    switch (f->t->devices[f->t->ifaces[iface].device].type) {
    case MCF_SWITCH:
    case MCF_REGION:
        switch_frame(f, iface, frame, n);
        break;
    case MCF_ROUTER:
    case MCF_BACKBONE:
        router_frame(f, iface, frame, n);
        break;
    case MCF_HOST:
        f->hosts[iface].frames_out++;
        f->callbacks.to_host(f->context, iface, frame, n);
        break;
    }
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
    size_t regions = (size_t)t->region_count;
    f->paths = calloc(regions * regions + 1, sizeof *f->paths);
    if (!f->paths)
        goto fail;
    for (size_t a = 0; a < regions; a++)
        for (size_t b = 0; b < regions; b++)
            f->paths[a * regions + b].settings = t->paths[a][b].settings;
    for (int i = 0; i < t->link_count; i++)
        f->links[i][0].settings = f->links[i][1].settings = t->links[i].settings;
    for (int i = 0; i < t->device_count; i++) {
        if (mcf_is_switch(t, i) && !(f->switches[i] = calloc(1, sizeof(switch_state))))
            goto fail;
        if (mcf_is_router(t, i) && !(f->routers[i] = calloc(1, sizeof(router_state))))
            goto fail;
    }
    for (int i = 0; i < t->iface_count; i++)
        if (t->ifaces[i].nat)
            f->routers[t->ifaces[i].device]->nat = 1;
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
        d->give_dns = has_nat(f, x->device, x->address);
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
    for (int i = 0; i < f->t->device_count; i++) {
        free(f->switches[i]);
        for (int k = 0; f->routers[i] && k < NEIGHBORS; k++)
            drop_waiting(&f->routers[i]->neighbors[k]);
        free(f->routers[i]);
    }
    for (int i = 0; i < f->t->iface_count; i++)
        free(f->dhcp[i]);
    mcf_shaper_free(&f->shaper);
    free(f->paths);
    free(f);
}

void mcf_fabric_from_host(mcf_fabric *f, int iface, const uint8_t *frame, size_t n, int64_t now)
{
    mcf_host_status *h = &f->hosts[iface];
    set_time(f, now);
    if (n < MCF_ETH || n > MCF_ETH_MAX)
        return;
    h->frames_in++;
    if (!(frame[6] & 1)) {
        if (memcmp(h->mac, frame + 6, 6) != 0)
            h->ip = 0;
        memcpy(h->mac, frame + 6, 6);
        h->has_mac = 1;
    }
    uint32_t ip = 0;
    if (mcf_get16(frame + 12) == MCF_TYPE_ARP && n >= 42)
        ip = mcf_get32(frame + 28);
    else if (mcf_get16(frame + 12) == MCF_TYPE_IP && n >= MCF_ETH + MCF_IP_HEADER)
        ip = mcf_get32(frame + 26);
    if (ip)
        h->ip = ip;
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
    int out = iface_toward(f, device, mcf_get32(p + 30));
    if (mcf_get32(p + 26) == f->internet_dns && out >= 0)
        rewrite_address(p, n, 26, f->t->ifaces[out].address);
    route(f, device, -1, p, n);
}

int64_t mcf_fabric_next(const mcf_fabric *f) { return mcf_shaper_next(&f->shaper); }

void mcf_fabric_run(mcf_fabric *f, int64_t now)
{
    mcf_shaped_frame *s;
    while ((s = mcf_shaper_pop(&f->shaper, now)) != NULL) {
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
    for (int d = 0; d < f->t->device_count; d++) {
        router_state *r = f->routers[d];
        for (int i = 0; r && i < NEIGHBORS; i++) {
            neighbor *e = &r->neighbors[i];
            if (!e->used || e->known || now - e->time < ARP_RETRY_MS)
                continue;
            if (e->tries < ARP_TRIES) {
                e->tries++;
                e->time = now;
                send_arp(f, e->iface, 1, broadcast, e->ip);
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
                send_error(f, d, iface, 3, 1, packets[k], lengths[k]);
                free(packets[k]);
            }
        }
    }
}

void mcf_fabric_unplugged(mcf_fabric *f, int iface)
{
    f->hosts[iface].has_mac = 0;
    f->hosts[iface].ip = 0;
}

mcf_host_status mcf_fabric_host_status(const mcf_fabric *f, int iface) { return f->hosts[iface]; }
