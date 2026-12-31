/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "common/ip6.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int mcf_ip6_read(const char *s, mcf_ip6 *out)
{
    uint8_t b[16] = {0};
    int count = 0, gap = -1; /* in groups of 2 bytes */
    if (s[0] == ':' && s[1] == ':') {
        gap = 0;
        s += 2;
    }
    while (*s) {
        unsigned value = 0;
        int digits = 0;
        for (; isxdigit((unsigned char)*s) && digits < 5; s++, digits++)
            value = value * 16 + (unsigned)(isdigit((unsigned char)*s) ? *s - '0' : tolower((unsigned char)*s) - 'a' + 10);
        if (!digits || digits > 4 || count == 8)
            return 0;
        b[2 * count] = (uint8_t)(value >> 8);
        b[2 * count++ + 1] = (uint8_t)value;
        if (!*s)
            break;
        if (*s++ != ':' || !*s)
            return 0;
        if (*s == ':') {
            if (gap >= 0)
                return 0;
            gap = count;
            s++;
        }
    }
    if (gap < 0 ? count != 8 : count > 7)
        return 0;
    memset(out, 0, sizeof *out);
    if (gap < 0)
        gap = count;
    memcpy(out->b, b, (size_t)gap * 2);
    memcpy(out->b + 16 - (count - gap) * 2, b + gap * 2, (size_t)(count - gap) * 2);
    return 1;
}

int mcf_ip6_read_prefix(const char *s, mcf_ip6 *out, int *bits)
{
    char ip[MCF_IP6_TEXT], *end;
    const char *slash = strchr(s, '/');
    if (!slash || (size_t)(slash - s) >= sizeof ip || !isdigit((unsigned char)slash[1]))
        return 0;
    memcpy(ip, s, (size_t)(slash - s));
    ip[slash - s] = '\0';
    const unsigned long n = strtoul(slash + 1, &end, 10);
    if (*end || n > 128 || !mcf_ip6_read(ip, out))
        return 0;
    *bits = (int)n;
    return 1;
}

void mcf_ip6_format(char out[MCF_IP6_TEXT], const mcf_ip6 *ip)
{
    unsigned group[8];
    int gap = -1, longest = 1; /* the first of the longest rows of zeros, if there are at least two */
    size_t n = 0;
    for (int i = 0; i < 8; i++)
        group[i] = (unsigned)ip->b[2 * i] << 8 | ip->b[2 * i + 1];
    for (int i = 0; i < 8; i++) {
        int length = 0;
        while (i + length < 8 && !group[i + length])
            length++;
        if (length > longest) {
            longest = length;
            gap = i;
        }
    }
    for (int i = 0; i < 8; i++) {
        if (i == gap) {
            n += (size_t)snprintf(out + n, MCF_IP6_TEXT - n, "::");
            i += longest - 1;
            continue;
        }
        n += (size_t)snprintf(out + n, MCF_IP6_TEXT - n, i && i != gap + longest ? ":%x" : "%x", group[i]);
    }
}

int mcf_ip6_same(const mcf_ip6 *a, const mcf_ip6 *b) { return !memcmp(a->b, b->b, 16); }

int mcf_ip6_near(const mcf_ip6 *a, const mcf_ip6 *b, int bits)
{
    const int whole = bits / 8, rest = bits % 8;
    return !memcmp(a->b, b->b, (size_t)whole) && (!rest || !((a->b[whole] ^ b->b[whole]) >> (8 - rest)));
}

mcf_ip6 mcf_ip6_network(const mcf_ip6 *ip, int bits)
{
    mcf_ip6 net = *ip;
    for (int i = 0; i < 16; i++) {
        const int keep = bits - 8 * i;
        if (keep < 8)
            net.b[i] &= (uint8_t)(keep <= 0 ? 0 : 0xFF << (8 - keep));
    }
    return net;
}

int mcf_ip6_is_none(const mcf_ip6 *ip)
{
    static const mcf_ip6 none;
    return mcf_ip6_same(ip, &none);
}

int mcf_ip6_is_local(const mcf_ip6 *ip) { return ip->b[0] == 0xFE && (ip->b[1] & 0xC0) == 0x80; }

mcf_ip6 mcf_ip6_from_ip(uint32_t ip)
{
    return (mcf_ip6){{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, (uint8_t)(ip >> 24), (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip}};
}

int mcf_ip6_is_ip(const mcf_ip6 *ip, uint32_t *out)
{
    static const uint8_t start[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    if (memcmp(ip->b, start, 12) != 0)
        return 0;
    if (out)
        *out = (uint32_t)ip->b[12] << 24 | (uint32_t)ip->b[13] << 16 | (uint32_t)ip->b[14] << 8 | ip->b[15];
    return 1;
}
