/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/ipv6.h"

#include <string.h>

#include "network/packet.h"

enum { ICMP = MCF_ETH + MCF_IP6_HEADER, TARGET = ICMP + 8, ROUTER_SECONDS = 1800, PREFIX_SECONDS = 3600 };

const mcf_ip6 mcf_ip6_all_nodes = {{0xFF, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}};
const mcf_ip6 mcf_ip6_all_routers = {{0xFF, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2}};

mcf_ip6 mcf_ip6_local(const uint8_t mac[6])
{
    return (mcf_ip6){{0xFE, 0x80, 0, 0, 0, 0, 0, 0, mac[0] ^ 2, mac[1], mac[2], 0xFF, 0xFE, mac[3], mac[4], mac[5]}};
}

size_t mcf_ip6_check(const uint8_t *p, size_t n)
{
    if (n < MCF_ETH + MCF_IP6_HEADER || p[MCF_ETH] >> 4 != 6)
        return 0;
    const size_t total = (size_t)MCF_ETH + MCF_IP6_HEADER + mcf_get16(p + MCF_ETH + 4);
    return total <= n ? total : 0;
}

size_t mcf_ip6_inner(const uint8_t *p, size_t n, int *protocol)
{
    size_t at = MCF_ETH + MCF_IP6_HEADER;
    int next = p[MCF_ETH + 6];
    while (next == 0 || next == 43 || next == 44 || next == 60) { /* hop-by-hop, routing, fragment, destination */
        if (n < at + 8 || (next == 44 && mcf_get16(p + at + 2) & 0xFFF8))
            return 0;
        const size_t length = next == 44 ? 8 : (size_t)(p[at + 1] + 1) * 8;
        next = p[at];
        at += length;
    }
    *protocol = next;
    return at <= n ? at : 0;
}

void mcf_ip6_wrap(uint8_t *p, const uint8_t to[6], const uint8_t from[6], int protocol, const mcf_ip6 *source,
                  const mcf_ip6 *dest, size_t payload)
{
    memcpy(p, to, 6);
    memcpy(p + 6, from, 6);
    mcf_put16(p + 12, MCF_TYPE_IP6);
    mcf_put32(p + MCF_ETH, 0x60000000);
    mcf_put16(p + MCF_ETH + 4, (uint32_t)payload);
    p[MCF_ETH + 6] = (uint8_t)protocol;
    p[MCF_IP6_HOPS] = 64;
    memcpy(p + MCF_IP6_SOURCE, source->b, 16);
    memcpy(p + MCF_IP6_DEST, dest->b, 16);
}

/* It covers the addresses too. */
static uint32_t icmp_sum(const uint8_t *p, size_t n)
{
    return mcf_sum(mcf_sum((uint32_t)(n - ICMP) + MCF_ICMP6, p + MCF_IP6_SOURCE, 32), p + ICMP, n - ICMP);
}

void mcf_icmp6_sign(uint8_t *p, size_t n)
{
    mcf_put16(p + ICMP + 2, 0);
    mcf_put16(p + ICMP + 2, mcf_checksum(icmp_sum(p, n)));
}

int mcf_icmp6_right(const uint8_t *p, size_t n) { return n >= ICMP + 4 && mcf_checksum(icmp_sum(p, n)) == 0; }

/* The Ethernet address of an IPv6 multicast address. */
static void multicast_mac(uint8_t out[6], const mcf_ip6 *to)
{
    out[0] = out[1] = 0x33;
    memcpy(out + 2, to->b + 12, 4);
}

static size_t finish(uint8_t *p, const uint8_t *to_mac, const uint8_t mac[6], const mcf_ip6 *source, const mcf_ip6 *to, size_t n)
{
    uint8_t group[6];
    multicast_mac(group, to);
    mcf_ip6_wrap(p, to_mac ? to_mac : group, mac, MCF_ICMP6, source, to, n - ICMP);
    p[MCF_IP6_HOPS] = 255; /* shows that no router has passed it on */
    mcf_icmp6_sign(p, n);
    return n;
}

static size_t put_mac(uint8_t *option, int kind, const uint8_t mac[6])
{
    option[0] = (uint8_t)kind;
    option[1] = 1;
    memcpy(option + 2, mac, 6);
    return 8;
}

size_t mcf_nd_ask(uint8_t *p, const uint8_t mac[6], const mcf_ip6 *wanted)
{
    const mcf_ip6 source = mcf_ip6_local(mac);
    /* A group with few members, by the end of the address. */
    const mcf_ip6 to = {{0xFF, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xFF, wanted->b[13], wanted->b[14], wanted->b[15]}};
    memset(p, 0, MCF_ND_LARGEST);
    p[ICMP] = MCF_ND_WANTED;
    memcpy(p + TARGET, wanted->b, 16);
    return finish(p, NULL, mac, &source, &to, TARGET + 16 + put_mac(p + TARGET + 16, MCF_ND_MAC, mac));
}

size_t mcf_nd_answer(uint8_t *p, const uint8_t mac[6], int router, const mcf_ip6 *found, const uint8_t to_mac[6], const mcf_ip6 *to)
{
    const int all = mcf_ip6_is_none(to);
    memset(p, 0, MCF_ND_LARGEST);
    p[ICMP] = MCF_ND_FOUND;
    p[ICMP + 4] = (uint8_t)((router ? 0x80 : 0) | (all ? 0 : 0x40 /* because it was asked */) | 0x20 /* replaces what was known */);
    memcpy(p + TARGET, found->b, 16);
    return finish(p, all ? NULL : to_mac, mac, found, all ? &mcf_ip6_all_nodes : to,
                  TARGET + 16 + put_mac(p + TARGET + 16, MCF_ND_TARGET_MAC, mac));
}

size_t mcf_nd_announce(uint8_t *p, const uint8_t mac[6], const mcf_ip6 *address, int bits, unsigned mtu,
                       const uint8_t *to_mac, const mcf_ip6 *to)
{
    const mcf_ip6 source = mcf_ip6_local(mac), net = mcf_ip6_network(address, bits);
    uint8_t *o = p + ICMP + 16;
    memset(p, 0, MCF_ND_LARGEST);
    p[ICMP] = MCF_ND_ROUTER;
    p[ICMP + 4] = 64; /* the hop limit to use */
    mcf_put16(p + ICMP + 6, ROUTER_SECONDS);
    o += put_mac(o, MCF_ND_MAC, mac);
    o[0] = 5;
    o[1] = 1;
    mcf_put32(o + 4, mtu);
    o += 8;
    o[0] = 3;
    o[1] = 4;
    o[2] = (uint8_t)bits;
    o[3] = bits == 64 ? 0xC0 : 0x80; /* this is all on the link, and with 64 bits they can make their own addresses */
    mcf_put32(o + 4, PREFIX_SECONDS);
    mcf_put32(o + 8, PREFIX_SECONDS / 2);
    memcpy(o + 16, net.b, 16);
    o += 32;
    return finish(p, to_mac, mac, &source, to ? to : &mcf_ip6_all_nodes, (size_t)(o - p));
}

/* The options behind the fixed part, whose size depends on the message. */
static size_t options_at(int type) { return type == MCF_ND_ROUTER_WANTED ? ICMP + 8 : type == MCF_ND_ROUTER ? ICMP + 16 : TARGET + 16; }

int mcf_nd_right(const uint8_t *p, size_t n)
{
    size_t at;
    if (n < ICMP + 8 || p[MCF_IP6_HOPS] != 255 || p[ICMP + 1] || n < (at = options_at(p[ICMP])) || !mcf_icmp6_right(p, n))
        return 0;
    for (; at < n; at += (size_t)p[at + 1] * 8)
        if (n - at < 8 || !p[at + 1] || (size_t)p[at + 1] * 8 > n - at)
            return 0;
    return 1;
}

const uint8_t *mcf_nd_mac(const uint8_t *p, size_t n, int option)
{
    for (size_t at = options_at(p[ICMP]); at < n; at += (size_t)p[at + 1] * 8)
        if (p[at] == option)
            return p + at + 2;
    return NULL;
}
