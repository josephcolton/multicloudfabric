/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_IPV6_H
#define MCF_IPV6_H

#include <stddef.h>
#include <stdint.h>

#include "common/ip6.h"

/*
 * Reads and builds IPv6 packets, and the ICMPv6 messages with which neighbors and
 * routers find each other (RFC 4861). All have an Ethernet header in front.
 */
enum {
    MCF_TYPE_IP6 = 0x86DD, MCF_IP6_HEADER = 40, MCF_IP6_LOWEST_MTU = 1280, MCF_ICMP6 = 58,
    MCF_IP6_SOURCE = 14 + 8, MCF_IP6_DEST = 14 + 24, MCF_IP6_HOPS = 14 + 7,
    MCF_IP6_UNREACHABLE = 1, MCF_IP6_TOO_BIG = 2, MCF_IP6_EXPIRED = 3,
    MCF_IP6_PING = 128, MCF_IP6_PONG = 129,
    MCF_ND_ROUTER_WANTED = 133, MCF_ND_ROUTER = 134, MCF_ND_WANTED = 135, MCF_ND_FOUND = 136, MCF_ND_REDIRECT = 137,
    MCF_ND_MAC = 1, MCF_ND_TARGET_MAC = 2 /* options */,
    MCF_ND_LARGEST = 128 /* of the messages made here, with all headers */
};

static inline mcf_ip6 mcf_ip6_at(const uint8_t *p)
{
    mcf_ip6 ip;
    for (int i = 0; i < 16; i++)
        ip.b[i] = p[i];
    return ip;
}

/* The link-local address that belongs to a MAC address. */
mcf_ip6 mcf_ip6_local(const uint8_t mac[6]);
extern const mcf_ip6 mcf_ip6_all_nodes, mcf_ip6_all_routers; /* ff02::1 and ff02::2 */

/* Checks a packet and returns its length without Ethernet padding, or 0 if it is bad. */
size_t mcf_ip6_check(const uint8_t *p, size_t n);
/* Where the header behind all extension headers is, and its protocol. Returns 0 if there is
 * none, or it is in another piece of the packet. */
size_t mcf_ip6_inner(const uint8_t *p, size_t n, int *protocol);
/* Builds the headers around a payload already in place. */
void mcf_ip6_wrap(uint8_t *p, const uint8_t to[6], const uint8_t from[6], int protocol, const mcf_ip6 *source,
                  const mcf_ip6 *dest, size_t payload);
/* Sets the checksum of an ICMPv6 message right behind the header, or says whether it is right. */
void mcf_icmp6_sign(uint8_t *p, size_t n);
int mcf_icmp6_right(const uint8_t *p, size_t n);

/* These build whole messages and return their length. 'mac' is the sender's. */
size_t mcf_nd_ask(uint8_t *p, const uint8_t mac[6], const mcf_ip6 *wanted);
/* The answer that 'found' is at 'mac', to one who asked. Without an address, they check whether it is free. */
size_t mcf_nd_answer(uint8_t *p, const uint8_t mac[6], int router, const mcf_ip6 *found, const uint8_t to_mac[6], const mcf_ip6 *to);
/* A router tells a network its prefix and MTU. 'to' and 'to_mac' are NULL for everybody. */
size_t mcf_nd_announce(uint8_t *p, const uint8_t mac[6], const mcf_ip6 *address, int bits, unsigned mtu,
                       const uint8_t *to_mac, const mcf_ip6 *to);
/* Whether a neighbor or router message is one that can be trusted to come from this link. */
int mcf_nd_right(const uint8_t *p, size_t n);
/* The MAC address in an option of such a message, or NULL. */
const uint8_t *mcf_nd_mac(const uint8_t *p, size_t n, int option);

#endif
