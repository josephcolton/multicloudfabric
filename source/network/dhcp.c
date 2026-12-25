/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/dhcp.h"

#include <string.h>

#include "network/packet.h"

enum { FREE, OFFERED, LEASED, DECLINED };
enum { DISCOVER = 1, OFFER, REQUEST, DECLINE, ACK, NAK, RELEASE, INFORM };
enum { OFFER_MS = 60000, DECLINE_MS = 600000, OPTIONS = 240 };

/* Finds an option of an exact length. */
static const uint8_t *option(const uint8_t *m, size_t length, uint8_t code, uint8_t size)
{
    for (size_t i = OPTIONS; i < length && m[i] != 255;) {
        if (m[i] == 0) {
            i++;
            continue;
        }
        if (i + 2 > length || i + 2 + m[i + 1] > length)
            break;
        if (m[i] == code)
            return m[i + 1] == size ? m + i + 2 : NULL;
        i += 2u + m[i + 1];
    }
    return NULL;
}

static mcf_dhcp_lease *by_mac(mcf_dhcp *d, const uint8_t *mac)
{
    for (int i = 0; i < MCF_DHCP_LEASES; i++)
        if ((d->leases[i].state == OFFERED || d->leases[i].state == LEASED) &&
            !memcmp(d->leases[i].mac, mac, 6))
            return &d->leases[i];
    return NULL;
}

static int available(mcf_dhcp *d, uint32_t ip, const uint8_t *mac)
{
    for (int i = 0; i < MCF_DHCP_LEASES; i++) {
        mcf_dhcp_lease *l = &d->leases[i];
        if (l->state != FREE && l->ip == ip &&
            (l->state == DECLINED || memcmp(l->mac, mac, 6) != 0))
            return 0;
    }
    return !d->taken(d->context, ip, mac);
}

static int in_range(const mcf_dhcp *d, uint32_t ip) { return ip >= d->first && ip <= d->last; }

/* May this client use this address? */
static int allowed(mcf_dhcp *d, uint32_t ip, uint32_t reserved, const uint8_t *mac)
{
    return reserved ? ip == reserved : in_range(d, ip) && available(d, ip, mac);
}

static uint32_t choose(mcf_dhcp *d, uint32_t reserved, uint32_t wanted, const uint8_t *mac)
{
    mcf_dhcp_lease *l = by_mac(d, mac);
    if (reserved)
        return reserved;
    if (l && allowed(d, l->ip, 0, mac))
        return l->ip;
    if (wanted && allowed(d, wanted, 0, mac))
        return wanted;
    /* Once every lease slot has been tried there is no room to record more. */
    for (uint32_t ip = d->first; ip <= d->last && ip - d->first < 4 * MCF_DHCP_LEASES; ip++)
        if (allowed(d, ip, 0, mac))
            return ip;
    return 0;
}

static int record(mcf_dhcp *d, const uint8_t *mac, uint32_t ip, uint8_t state, int64_t expires)
{
    mcf_dhcp_lease *l = by_mac(d, mac);
    for (int i = 0; !l && i < MCF_DHCP_LEASES; i++)
        if (d->leases[i].state == FREE)
            l = &d->leases[i];
    if (!l)
        return 0;
    memcpy(l->mac, mac, 6);
    l->ip = ip;
    l->state = state;
    l->expires = expires;
    return 1;
}

static uint8_t *put_option(uint8_t *p, uint8_t code, uint32_t value)
{
    p[0] = code;
    p[1] = 4;
    mcf_put32(p + 2, value);
    return p + 6;
}

static size_t answer(const mcf_dhcp *d, const uint8_t *m, uint8_t type, uint32_t ip,
                     uint8_t *r, uint32_t *to)
{
    uint32_t client = mcf_get32(m + 12);
    memset(r, 0, MCF_DHCP_REPLY);
    r[0] = 2;
    r[1] = 1;
    r[2] = 6;
    memcpy(r + 4, m + 4, 4);   /* transaction */
    memcpy(r + 10, m + 10, 2); /* flags */
    if (type != NAK)
        memcpy(r + 12, m + 12, 4);
    mcf_put32(r + 16, ip);
    memcpy(r + 28, m + 28, 16); /* client's MAC address */
    memcpy(r + 236, "\x63\x82\x53\x63", 4);
    uint8_t *p = r + OPTIONS;
    *p++ = 53;
    *p++ = 1;
    *p++ = type;
    p = put_option(p, 54, d->server);
    if (type != NAK) {
        if (ip) { /* an INFORM already has its address */
            p = put_option(p, 51, MCF_DHCP_LEASE_SECONDS);
            p = put_option(p, 58, MCF_DHCP_LEASE_SECONDS / 2);
            p = put_option(p, 59, MCF_DHCP_LEASE_SECONDS / 8 * 7);
        }
        p = put_option(p, 1, d->mask);
        p = put_option(p, 3, d->server);
        p = put_option(p, 28, d->server | ~d->mask);
        if (d->mtu) {
            *p++ = 26;
            *p++ = 2;
            mcf_put16(p, d->mtu);
            p += 2;
        }
        if (d->give_dns)
            p = put_option(p, 6, d->server);
    }
    *p = 255;
    if (type == NAK || (!client && m[10] & 0x80))
        *to = 0xFFFFFFFFu;
    else
        *to = client ? client : ip;
    return 300; /* the shortest reply that all clients accept */
}

size_t mcf_dhcp_handle(mcf_dhcp *d, const uint8_t *m, size_t length, uint32_t reserved,
                       int64_t now, uint8_t reply[MCF_DHCP_REPLY], uint32_t *to)
{
    if (length < OPTIONS || m[0] != 1 || m[1] != 1 || m[2] != 6 ||
        memcmp(m + 236, "\x63\x82\x53\x63", 4) != 0)
        return 0;
    const uint8_t *type = option(m, length, 53, 1), *wanted = option(m, length, 50, 4),
                  *server = option(m, length, 54, 4), *mac = m + 28;
    if (!type || (server && mcf_get32(server) != d->server && *type != REQUEST))
        return 0;
    for (int i = 0; i < MCF_DHCP_LEASES; i++)
        if (d->leases[i].state != FREE && d->leases[i].expires <= now)
            d->leases[i].state = FREE;

    mcf_dhcp_lease *l = by_mac(d, mac);
    uint32_t client = mcf_get32(m + 12), ip;
    switch (*type) {
    case DISCOVER:
        ip = choose(d, reserved, wanted ? mcf_get32(wanted) : 0, mac);
        if (!ip)
            return 0;
        /* Offering again must not shorten a lease that is in use. */
        if (!(l && l->state == LEASED && l->ip == ip) &&
            !record(d, mac, ip, OFFERED, now + OFFER_MS))
            return 0;
        return answer(d, m, OFFER, ip, reply, to);
    case REQUEST:
        if (server && mcf_get32(server) != d->server) {
            if (l && l->state == OFFERED)
                l->state = FREE; /* the client chose another server */
            return 0;
        }
        ip = wanted ? mcf_get32(wanted) : client;
        if (!ip)
            return 0;
        if (!allowed(d, ip, reserved, mac) ||
            !record(d, mac, ip, LEASED, now + (int64_t)MCF_DHCP_LEASE_SECONDS * 1000))
            return answer(d, m, NAK, 0, reply, to);
        return answer(d, m, ACK, ip, reply, to);
    case DECLINE: /* the client found somebody else using the address */
        if (l && wanted && l->ip == mcf_get32(wanted)) {
            l->state = DECLINED;
            l->expires = now + DECLINE_MS;
        }
        return 0;
    case RELEASE:
        if (l && l->ip == client)
            l->state = FREE;
        return 0;
    case INFORM:
        return client ? answer(d, m, ACK, 0, reply, to) : 0;
    default:
        return 0;
    }
}
