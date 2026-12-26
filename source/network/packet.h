/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_PACKET_H
#define MCF_PACKET_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Reading and writing packet fields, which are big-endian and unaligned. */
enum {
    MCF_ETH = 14, MCF_IP_HEADER = 20, MCF_ETH_MAX = MCF_ETH + 9000,
    MCF_TYPE_IP = 0x0800, MCF_TYPE_ARP = 0x0806, MCF_TYPE_VLAN = 0x8100, MCF_TAG = 4 /* bytes, before the type */,
    MCF_ICMP = 1, MCF_TCP = 6, MCF_UDP = 17
};

static inline uint16_t mcf_get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline uint32_t mcf_get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static inline void mcf_put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void mcf_put32(uint8_t *p, uint32_t v) { mcf_put16(p, v >> 16); mcf_put16(p + 2, v); }

static inline size_t mcf_tag_size(const uint8_t *frame, size_t n)
{
    return n >= MCF_ETH + MCF_TAG && mcf_get16(frame + 12) == MCF_TYPE_VLAN ? MCF_TAG : 0;
}

/* Adds data to a running checksum. Only the last piece may have an odd length. */
static inline uint32_t mcf_sum(uint32_t sum, const uint8_t *p, size_t n)
{
    for (; n > 1; p += 2, n -= 2)
        sum += mcf_get16(p);
    if (n)
        sum += (uint32_t)p[0] << 8;
    return sum;
}
static inline uint16_t mcf_checksum(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

/* Builds the Ethernet and IPv4 headers around a payload already in place. */
static inline void mcf_ip_header(uint8_t *f, const uint8_t to[6], const uint8_t from[6],
                                 uint8_t protocol, uint32_t source, uint32_t dest,
                                 size_t payload)
{
    memcpy(f, to, 6);
    memcpy(f + 6, from, 6);
    mcf_put16(f + 12, MCF_TYPE_IP);
    memset(f + MCF_ETH, 0, MCF_IP_HEADER);
    f[14] = 0x45;
    mcf_put16(f + 16, (uint32_t)(MCF_IP_HEADER + payload));
    f[22] = 64;
    f[23] = protocol;
    mcf_put32(f + 26, source);
    mcf_put32(f + 30, dest);
    mcf_put16(f + 24, mcf_checksum(mcf_sum(0, f + MCF_ETH, MCF_IP_HEADER)));
}

#endif
