/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/egress.h"

#include <stdlib.h>
#include <string.h>

#include "network/ipv6.h"
#include "network/packet.h"

typedef struct {
    mcf_egress_status now;
    int everything, subnet, count; /* count: addresses, if it is neither */
    /* Those of IPv4 as in mcf_ip6_from_ip(). A subnet is only for its own kind. */
    int six, bits;
    mcf_ip6 network, addresses[MCF_RULE_ADDRESSES];
} entry;

struct mcf_book {
    mcf_egress_find find;
    void *context;
    entry entries[MCF_MAX_EGRESS]; /* those of an interface are together */
    int count;
    int first[MCF_MAX_IFACES]; /* the first entry of each interface, or -1 */
    int regions;
    mcf_region_cost *cloud;    /* a row for each region sent from, with one more for the internet */
};

static void refresh(mcf_book *b, entry *e)
{
    if (!e->everything && !e->subnet)
        e->count = b->find(b->context, e->now.set.to, e->addresses);
}

void mcf_book_refresh(mcf_book *b)
{
    for (int i = 0; i < b->count; i++)
        refresh(b, &b->entries[i]);
}

static void find_first(mcf_book *b)
{
    for (int i = 0; i < MCF_MAX_IFACES; i++)
        b->first[i] = -1;
    for (int i = b->count - 1; i >= 0; i--)
        b->first[b->entries[i].now.set.iface] = i;
}

const char *mcf_book_set(mcf_book *b, const mcf_egress *rule)
{
    const int everything = !strcmp(rule->to, "default");
    uint32_t network, mask;
    int at = b->first[rule->iface];
    for (; at >= 0 && at < b->count && b->entries[at].now.set.iface == rule->iface; at++) {
        if (!strcmp(b->entries[at].now.set.to, rule->to)) {
            b->entries[at].now.set.price = rule->price; /* what was sent before keeps its cost */
            return NULL;
        }
        if (b->entries[at].everything)
            break; /* this goes before it */
    }
    if (b->count == MCF_MAX_EGRESS)
        return "there are too many egress costs";
    if (at < 0)
        at = b->count;
    memmove(&b->entries[at + 1], &b->entries[at], (size_t)(b->count - at) * sizeof *b->entries);
    entry *e = &b->entries[at];
    memset(e, 0, sizeof *e);
    e->now.set = *rule;
    e->everything = everything;
    e->subnet = e->six = mcf_read_subnet6(rule->to, &e->network, &e->bits);
    if (!e->six && mcf_read_subnet(rule->to, &network, &mask)) {
        e->subnet = 1;
        e->network = mcf_ip6_from_ip(network);
        for (e->bits = 96; mask; mask <<= 1)
            e->bits++;
    }
    b->count++;
    find_first(b);
    refresh(b, e);
    return NULL;
}

const char *mcf_book_remove(mcf_book *b, int iface, const char *to)
{
    for (int i = 0; i < b->count; i++)
        if (b->entries[i].now.set.iface == iface && !strcmp(b->entries[i].now.set.to, to)) {
            memmove(&b->entries[i], &b->entries[i + 1], (size_t)(--b->count - i) * sizeof *b->entries);
            find_first(b);
            return NULL;
        }
    return "there is no egress cost for that destination there";
}

mcf_book *mcf_book_new(const mcf_topology *t, mcf_egress_find find, void *context)
{
    mcf_book *b = calloc(1, sizeof *b);
    if (!b)
        return NULL;
    b->find = find;
    b->context = context;
    b->regions = t->region_count;
    b->cloud = calloc((size_t)b->regions * ((size_t)b->regions + 1) + 1, sizeof *b->cloud);
    if (!b->cloud) {
        free(b);
        return NULL;
    }
    for (int from = 0; from < b->regions; from++)
        for (int to = 0; to <= b->regions; to++) {
            const mcf_region_path *path = to < b->regions ? &t->paths[from][to] : &t->internet[from];
            *mcf_book_region(b, from, to) = (mcf_region_cost){.priced = path->has_price, .price = path->price};
        }
    find_first(b);
    for (int i = 0; i < t->egress_count; i++)
        mcf_book_set(b, &t->egress[i]);
    return b;
}

void mcf_book_free(mcf_book *b)
{
    if (b)
        free(b->cloud);
    free(b);
}

mcf_region_cost *mcf_book_region(mcf_book *b, int from, int to) { return &b->cloud[(size_t)from * ((size_t)b->regions + 1) + (size_t)to]; }

/* Reads where an IP packet goes, and returns its size. Or returns 0, if it costs nothing: what goes to
 * everybody nearby, such as DHCP, and that with which neighbors find each other, like ARP. */
static uint32_t read_packet(const uint8_t *frame, size_t length, mcf_ip6 *dest, int *six)
{
    const size_t l4 = MCF_ETH + MCF_IP6_HEADER;
    *six = 0;
    if (length >= MCF_ETH + MCF_IP_HEADER && mcf_get16(frame + 12) == MCF_TYPE_IP) {
        *dest = mcf_ip6_from_ip(mcf_get32(frame + 30));
        return mcf_get32(frame + 30) >> 28 >= 14 ? 0 : mcf_get16(frame + 16);
    }
    if (length < l4 || mcf_get16(frame + 12) != MCF_TYPE_IP6)
        return 0;
    *six = 1;
    *dest = mcf_ip6_at(frame + MCF_IP6_DEST);
    if (dest->b[0] == 0xFF || (frame[MCF_ETH + 6] == MCF_ICMP6 && length > l4 && frame[l4] >= MCF_ND_ROUTER_WANTED && frame[l4] <= MCF_ND_REDIRECT))
        return 0;
    return MCF_IP6_HEADER + mcf_get16(frame + MCF_ETH + 4);
}

void mcf_book_add_region(mcf_book *b, int from, int to, const uint8_t *frame, size_t length)
{
    mcf_ip6 dest;
    int six;
    mcf_region_cost *c = mcf_book_region(b, from, to);
    const uint32_t bytes = c->priced ? read_packet(frame, length, &dest, &six) : 0;
    c->bytes += bytes;
    c->cost += bytes * c->price / 1e9;
}

static int fits(const entry *e, const mcf_ip6 *dest, int six)
{
    if (e->everything || (e->subnet && e->six == six && mcf_ip6_near(&e->network, dest, e->bits)))
        return 1;
    for (int i = 0; !e->subnet && i < e->count; i++)
        if (mcf_ip6_same(&e->addresses[i], dest))
            return 1;
    return 0;
}

void mcf_book_add(mcf_book *b, int iface, const uint8_t *frame, size_t length)
{
    mcf_ip6 dest;
    int i = b->first[iface], six;
    const uint32_t bytes = i < 0 ? 0 : read_packet(frame, length, &dest, &six);
    for (; bytes && i < b->count && b->entries[i].now.set.iface == iface; i++)
        if (fits(&b->entries[i], &dest, six)) {
            b->entries[i].now.bytes += bytes;
            b->entries[i].now.cost += bytes * b->entries[i].now.set.price / 1e9;
            return;
        }
}

void mcf_book_clear(mcf_book *b)
{
    for (int i = 0; i < b->count; i++) {
        b->entries[i].now.bytes = 0;
        b->entries[i].now.cost = 0;
    }
    for (int from = 0; from < b->regions; from++)
        for (int to = 0; to <= b->regions; to++) {
            mcf_book_region(b, from, to)->bytes = 0;
            mcf_book_region(b, from, to)->cost = 0;
        }
}

int mcf_book_rule(const mcf_book *b, int i, mcf_egress_status *out)
{
    if (i < 0 || i >= b->count)
        return 0;
    *out = b->entries[i].now;
    return 1;
}

double mcf_book_cost(const mcf_book *b, int iface)
{
    double sum = 0;
    int i = b->first[iface];
    if (i < 0)
        return -1;
    for (; i < b->count && b->entries[i].now.set.iface == iface; i++)
        sum += b->entries[i].now.cost;
    return sum;
}
