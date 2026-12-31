/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/routing.h"

#include <stdlib.h>
#include <string.h>

/* How good a way is. By throughput the widest is best, which is as wide as its
 * narrowest link. The cost decides between equals, and otherwise alone: a delay
 * in microseconds times HOP if it counts, plus the number of hops. */
enum { HOP = 1024 };
#define UNLIMITED UINT64_MAX
typedef struct { uint64_t width, cost; } quality; /* a width of 0 is no way */
typedef struct { quality q; mcf_route way; int exit, next; /* the next router's interface, or -1 */ } path;

struct mcf_routing {
    const mcf_topology *t;
    int six; /* it is for IPv6, so only interfaces with such an address count */
    int count, *number; /* routers, and each device's row below, or -1 */
    path *next;         /* [from][to], of routers that share a LAN */
    path *best;         /* [to][from], where 'to' is a LAN as in mcf_iface.lan, or the internet */
    uint8_t cut[MCF_MAX_LINKS];
    const mcf_manual_routes *manual;
};

static int better(quality a, quality b)
{
    return a.width != b.width ? a.width > b.width : a.width && a.cost < b.cost;
}

static quality join(quality a, quality b)
{
    return (quality){a.width < b.width ? a.width : b.width, a.cost + b.cost};
}

/* Whether this device is a router that knows only its own networks and what it was told. */
static int is_manual(const mcf_routing *r, int device) { return r->t->routing == MCF_MANUAL && r->number[device] >= 0; }

static quality of_link(const mcf_topology *t, int link)
{
    const mcf_link_settings *s = &t->links[link].settings;
    return (quality){t->routing == MCF_BY_THROUGHPUT && s->bandwidth_bps ? s->bandwidth_bps : UNLIMITED,
                     t->routing == MCF_BY_LATENCY ? s->delay_us * HOP : 0};
}

static int has_address(const mcf_routing *r, const mcf_iface *x) { return r->six ? x->bits6 != 0 : x->address != 0; }

static int usable(const mcf_routing *r, int i)
{
    const mcf_topology *t = r->t;
    const mcf_iface *x = &t->ifaces[i];
    return has_address(r, x) && x->link >= 0 && !r->cut[x->link] && t->devices[x->device].type == MCF_ROUTER;
}

/* --- Manual routes ---------------------------------------------------------- */

/* The interface that a manual route uses, or -1 if that is cut off. */
static int leaves_at(const mcf_routing *r, const mcf_manual_route *m)
{
    const int i = m->six ? mcf_topology_toward6(r->t, m->device, &m->via6) : mcf_topology_toward(r->t, m->device, m->via);
    return i >= 0 && usable(r, i) ? i : -1;
}

/* The smallest network with this address counts, and between equals the router's own. */
static mcf_route look_up(const mcf_routing *r, int device, uint32_t ip)
{
    const mcf_topology *t = r->t;
    mcf_route way = {-1, 0};
    uint32_t mask = 0;
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (x->device == device && usable(r, i) && !((x->address ^ ip) & x->mask) && x->mask > mask) {
            way = (mcf_route){i, ip};
            mask = x->mask;
        }
    }
    for (int i = 0; i < r->manual->count; i++) {
        const mcf_manual_route *m = &r->manual->list[i];
        if (m->device != device || m->six || (m->network ^ ip) & m->mask || (way.iface >= 0 && m->mask <= mask))
            continue;
        const int out = leaves_at(r, m);
        if (out >= 0) {
            way = (mcf_route){out, m->via};
            mask = m->mask;
        }
    }
    return way;
}

static const mcf_manual_route *default_route(const mcf_routing *r, int device)
{
    for (int i = 0; i < r->manual->count; i++) {
        const mcf_manual_route *m = &r->manual->list[i];
        if (m->device == device && !m->six && !m->mask && leaves_at(r, m) >= 0)
            return m;
    }
    return NULL;
}

static int has_internet(const mcf_topology *t, int device)
{
    for (int i = 0; i < t->iface_count; i++)
        if (t->ifaces[i].device == device && t->ifaces[i].nat)
            return 1;
    return 0;
}

/* Follows the default routes to a router whose own one is the internet. */
static int look_up_exit(const mcf_routing *r, int device, mcf_route *way)
{
    const mcf_topology *t = r->t;
    *way = (mcf_route){-1, 0};
    for (int at = device, steps = 0; steps <= r->count; steps++) {
        const mcf_manual_route *m = default_route(r, at);
        if (!m)
            return has_internet(t, at) ? at : -1;
        const int out = leaves_at(r, m);
        if (at == device && !steps)
            *way = (mcf_route){out, m->via};
        int next = -1;
        for (int i = 0; i < t->iface_count; i++)
            if (usable(r, i) && t->ifaces[i].lan == t->ifaces[out].lan && t->ifaces[i].address == m->via)
                next = t->ifaces[i].device;
        if (next < 0)
            return -1;
        at = next;
    }
    return -1; /* they lead in a circle */
}

/* The routes themselves, after the router's own networks. */
static int list_manual(const mcf_routing *r, int device, mcf_route_entry *out, int count)
{
    for (int i = 0; i < r->manual->count; i++) {
        const mcf_manual_route *m = &r->manual->list[i];
        if (m->device == device && !m->six)
            out[count++] = (mcf_route_entry){.network = m->network, .mask = m->mask, .hops = -1, .manual = 1,
                                             .way = {mcf_topology_toward(r->t, device, m->via), m->via},
                                             .unusable = leaves_at(r, m) < 0};
    }
    if (!default_route(r, device) && has_internet(r->t, device))
        out[count++] = (mcf_route_entry){.way = {-1, 0}, .hops = -1};
    return count;
}

/* --- Routes that routers find ------------------------------------------------- */

/* The way from an interface to all others on its LAN. A LAN has no loops, so
 * there is only one to each. Those behind a cut link keep a width of 0. */
static void cross_lan(const mcf_routing *r, int out, int vlan, quality so_far, quality *q)
{
    const mcf_topology *t = r->t;
    const int in = mcf_topology_peer(t, out), link = t->ifaces[out].link;
    if (in < 0 || r->cut[link])
        return;
    const int d = t->ifaces[in].device, trunk = t->links[link].trunk != MCF_ACCESS;
    so_far = join(so_far, of_link(t, link));
    if (!trunk)
        vlan = t->links[link].vlan ? t->links[link].vlan : 1;
    if (!mcf_is_switch(t, d)) {
        const int i = trunk ? mcf_vlan_iface(t, in, vlan) : in;
        if (i >= 0)
            q[i] = so_far;
        return;
    }
    for (int i = 0; i < t->iface_count; i++)
        if (i != in && t->ifaces[i].device == d && t->ifaces[i].link >= 0 &&
            (!t->has_vlans[d] || mcf_link_carries(t, t->ifaces[i].link, vlan)))
            cross_lan(r, i, vlan, so_far, q);
}

static int connect_neighbors(mcf_routing *r)
{
    const mcf_topology *t = r->t;
    size_t n = (size_t)t->iface_count + 1;
    quality *q = calloc(n, sizeof *q);
    for (int i = 0; q && i < t->iface_count; i++) {
        if (!usable(r, i))
            continue;
        memset(q, 0, (size_t)t->iface_count * sizeof *q);
        cross_lan(r, i, t->ifaces[i].vlan ? t->ifaces[i].vlan : 1, (quality){UNLIMITED, 0}, q);
        for (int k = 0; k < t->iface_count; k++) {
            const mcf_iface *a = &t->ifaces[i], *b = &t->ifaces[k];
            if (!usable(r, k) || a->lan != b->lan || a->device == b->device)
                continue;
            path *p = &r->next[r->number[a->device] * r->count + r->number[b->device]];
            quality hop = join(q[k], (quality){UNLIMITED, 1});
            if (better(hop, p->q))
                *p = (path){hop, {i, b->address}, -1, k};
        }
    }
    int ok = q != NULL;
    free(q);
    return ok;
}

/* Dijkstra's algorithm, backwards from one destination: 'best' begins with the
 * routers that are there already. Each router uses the way of the next one, so
 * no two can send a packet back and forth. */
static void spread(const mcf_routing *r, path *best, char *done)
{
    memset(done, 0, (size_t)r->count);
    for (;;) {
        int at = -1;
        for (int i = 0; i < r->count; i++)
            if (!done[i] && best[i].q.width && (at < 0 || better(best[i].q, best[at].q)))
                at = i;
        if (at < 0)
            return;
        done[at] = 1;
        for (int i = 0; i < r->count; i++) {
            const path *hop = &r->next[i * r->count + at];
            quality q = join(hop->q, best[at].q);
            if (!done[i] && better(q, best[i].q))
                best[i] = (path){q, hop->way, best[at].exit, hop->next};
        }
    }
}

static mcf_routing *find_ways(const mcf_topology *t, const uint8_t *cut, const mcf_manual_routes *manual, int six)
{
    mcf_routing *r = calloc(1, sizeof *r);
    if (!r)
        return NULL;
    r->t = t;
    r->manual = manual;
    r->six = six;
    if (cut)
        memcpy(r->cut, cut, (size_t)t->link_count);
    r->number = calloc((size_t)t->device_count + 1, sizeof *r->number);
    for (int d = 0; r->number && d < t->device_count; d++)
        r->number[d] = t->devices[d].type == MCF_ROUTER ? r->count++ : -1;
    size_t n = (size_t)r->count;
    char *done = malloc(n + 1);
    r->next = calloc(n * n + 1, sizeof *r->next);
    r->best = calloc(((size_t)t->iface_count + 1) * n + 1, sizeof *r->best);
    if (!r->number || !done || !r->next || !r->best || !connect_neighbors(r)) {
        free(done);
        mcf_routing_free(r);
        return NULL;
    }
    for (size_t i = 0; i < ((size_t)t->iface_count + 1) * n; i++)
        r->best[i] = (path){{0, 0}, {-1, 0}, -1, -1};
    path *internet = &r->best[(size_t)t->iface_count * n];
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        int row = r->number[x->device];
        if (row >= 0 && x->nat)
            internet[row] = (path){{UNLIMITED, 0}, {-1, 0}, x->device, -1};
        if (!usable(r, i))
            continue;
        /* The router's own link to the LAN counts too. */
        path *p = &r->best[(size_t)x->lan * n + (size_t)row];
        quality q = of_link(t, x->link);
        if (better(q, p->q))
            *p = (path){q, {-1, 0}, -1, -1};
    }
    for (int lan = 0; lan <= t->iface_count; lan++)
        spread(r, &r->best[(size_t)lan * n], done);
    free(done);
    return r;
}

mcf_routing *mcf_routing_new(const mcf_topology *t, const uint8_t *cut, const mcf_manual_routes *manual)
{
    return find_ways(t, cut, manual, 0);
}

mcf_routing *mcf_routing_new6(const mcf_topology *t, const uint8_t *cut, const mcf_manual_routes *manual)
{
    return find_ways(t, cut, manual, 1);
}

void mcf_routing_free(mcf_routing *r)
{
    if (!r)
        return;
    free(r->number);
    free(r->next);
    free(r->best);
    free(r);
}

mcf_route mcf_routing_find(const mcf_routing *r, int device, uint32_t ip)
{
    const mcf_topology *t = r->t;
    mcf_route none = {-1, 0};
    int lan = -1;
    if (is_manual(r, device))
        return look_up(r, device, ip);
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (x->link < 0 || !x->address || (x->address ^ ip) & x->mask)
            continue;
        /* A router's own network may have another way in. Others have no choice. */
        if (x->device == device && (r->number[device] < 0 || !r->cut[x->link]))
            return (mcf_route){i, ip};
        if (lan < 0 && t->devices[x->device].type == MCF_ROUTER)
            lan = x->lan;
    }
    if (t->devices[device].type == MCF_TEST) {
        for (int i = 0; i < t->iface_count; i++)
            if (t->ifaces[i].device == device && t->ifaces[i].link >= 0 && t->ifaces[i].gateway)
                return (mcf_route){i, t->ifaces[i].gateway};
        return none;
    }
    return lan < 0 || r->number[device] < 0 ? none : r->best[lan * r->count + r->number[device]].way;
}

int mcf_routing_known(const mcf_routing *r, uint32_t ip)
{
    for (int i = 0; i < r->t->iface_count; i++) {
        const mcf_iface *x = &r->t->ifaces[i];
        if (x->link >= 0 && x->address && !((x->address ^ ip) & x->mask))
            return 1;
    }
    return 0;
}

int mcf_routing_known6(const mcf_routing *r, const mcf_ip6 *ip)
{
    for (int i = 0; i < r->t->iface_count; i++) {
        const mcf_iface *x = &r->t->ifaces[i];
        if (x->link >= 0 && x->bits6 && mcf_ip6_near(&x->address6, ip, x->bits6))
            return 1;
    }
    return 0;
}

int mcf_routing_exit(const mcf_routing *r, int device, mcf_route *way)
{
    if (r->number[device] < 0)
        return -1;
    if (is_manual(r, device))
        return look_up_exit(r, device, way);
    const path *p = &r->best[r->t->iface_count * r->count + r->number[device]];
    if (p->exit >= 0)
        *way = p->way;
    return p->exit;
}

static mcf_route_entry describe(const mcf_routing *r, const mcf_iface *to, const path *p)
{
    mcf_route_entry e = {.way = p->way, .hops = (int)(p->q.cost % HOP), .delay_us = p->q.cost / HOP};
    if (to) {
        e.network = to->address & to->mask;
        e.mask = to->mask;
    }
    if (r->t->routing == MCF_BY_THROUGHPUT && p->q.width != UNLIMITED)
        e.bandwidth_bps = p->q.width;
    return e;
}

/* Its own networks first, then the others in order, and everything else last. */
static int compare_routes(const void *a, const void *b)
{
    const mcf_route_entry *x = a, *y = b;
    if (!x->mask != !y->mask)
        return x->mask ? -1 : 1;
    if (x->direct != y->direct)
        return x->direct ? -1 : 1;
    return x->network != y->network ? (x->network < y->network ? -1 : 1) : x->mask < y->mask ? -1 : x->mask > y->mask;
}

int mcf_routing_list(const mcf_routing *r, int device, mcf_route_entry *out)
{
    const mcf_topology *t = r->t;
    const int manual = is_manual(r, device);
    int count = 0, row = r->number[device];
    for (int own = 1; own >= manual; own--)
        for (int i = 0; i < t->iface_count; i++) {
            const mcf_iface *x = &t->ifaces[i];
            int known = 0;
            if (x->link < 0 || !x->address || (x->device == device) != own || (!own && (row < 0 || !usable(r, i))) ||
                (own && row >= 0 && r->cut[x->link]))
                continue;
            for (int k = 0; k < count; k++)
                known |= out[k].network == (x->address & x->mask) && out[k].mask == x->mask;
            if (known)
                continue;
            if (own) {
                out[count] = describe(r, x, &(path){{UNLIMITED, 0}, {i, 0}, -1, -1});
                out[count++].direct = 1;
            } else {
                const path *p = &r->best[x->lan * r->count + row];
                if (p->q.width && p->way.iface >= 0)
                    out[count++] = describe(r, x, p);
            }
        }
    if (manual) {
        count = list_manual(r, device, out, count);
    } else if (row >= 0) {
        const path *p = &r->best[t->iface_count * r->count + row];
        if (p->exit >= 0)
            out[count++] = describe(r, NULL, p);
    }
    for (int i = 0; i < t->iface_count && t->devices[device].type == MCF_TEST; i++)
        if (t->ifaces[i].device == device && t->ifaces[i].link >= 0 && t->ifaces[i].gateway) {
            out[count++] = (mcf_route_entry){.way = {i, t->ifaces[i].gateway}, .hops = -1};
            break;
        }
    qsort(out, (size_t)count, sizeof *out, compare_routes);
    return count;
}

/* --- IPv6 --------------------------------------------------------------------- */

/* As look_up. */
static mcf_route6 look_up6(const mcf_routing *r, int device, const mcf_ip6 *ip)
{
    const mcf_topology *t = r->t;
    mcf_route6 way = {-1, {{0}}};
    int bits = -1;
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (x->device == device && usable(r, i) && x->bits6 > bits && mcf_ip6_near(&x->address6, ip, x->bits6)) {
            way = (mcf_route6){i, *ip};
            bits = x->bits6;
        }
    }
    for (int i = 0; i < r->manual->count; i++) {
        const mcf_manual_route *m = &r->manual->list[i];
        if (m->device != device || !m->six || m->bits6 <= bits || !mcf_ip6_near(&m->network6, ip, m->bits6))
            continue;
        const int out = leaves_at(r, m);
        if (out >= 0) {
            way = (mcf_route6){out, m->via6};
            bits = m->bits6;
        }
    }
    return way;
}

mcf_route6 mcf_routing_find6(const mcf_routing *r, int device, const mcf_ip6 *ip)
{
    const mcf_topology *t = r->t;
    const mcf_route6 none = {-1, {{0}}};
    int lan = -1;
    if (is_manual(r, device))
        return look_up6(r, device, ip);
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (x->link < 0 || !x->bits6 || !mcf_ip6_near(&x->address6, ip, x->bits6))
            continue;
        /* A router's own network may have another way in. Others have no choice. */
        if (x->device == device && (r->number[device] < 0 || !r->cut[x->link]))
            return (mcf_route6){i, *ip};
        if (t->devices[x->device].type == MCF_ROUTER)
            lan = x->lan;
    }
    for (int i = 0; i < t->iface_count && r->number[device] < 0; i++)
        if (t->ifaces[i].device == device && t->ifaces[i].link >= 0 && !mcf_ip6_is_none(&t->ifaces[i].gateway6))
            return (mcf_route6){i, t->ifaces[i].gateway6};
    if (lan < 0 || r->number[device] < 0)
        return none;
    const path *p = &r->best[lan * r->count + r->number[device]];
    return p->next < 0 ? none : (mcf_route6){p->way.iface, t->ifaces[p->next].address6};
}

/* Its own networks first, then the others in order, and everything else last. */
static int compare_routes6(const void *a, const void *b)
{
    const mcf_route_entry *x = a, *y = b;
    if (!x->bits6 != !y->bits6)
        return x->bits6 ? -1 : 1;
    if (x->direct != y->direct)
        return x->direct ? -1 : 1;
    const int order = memcmp(x->network6.b, y->network6.b, 16);
    return order ? order : x->bits6 - y->bits6;
}

int mcf_routing_list6(const mcf_routing *r, int device, mcf_route_entry *out)
{
    const mcf_topology *t = r->t;
    const int manual = is_manual(r, device), row = r->number[device];
    int count = 0;
    for (int own = 1; own >= manual; own--)
        for (int i = 0; i < t->iface_count; i++) {
            const mcf_iface *x = &t->ifaces[i];
            const mcf_ip6 net = mcf_ip6_network(&x->address6, x->bits6);
            int known = 0;
            if (x->link < 0 || !x->bits6 || (x->device == device) != own || (!own && (row < 0 || !usable(r, i))) ||
                (own && row >= 0 && r->cut[x->link]))
                continue;
            for (int k = 0; k < count; k++)
                known |= mcf_ip6_same(&out[k].network6, &net);
            const path direct = {{UNLIMITED, 0}, {i, 0}, -1, -1}, *p = own ? &direct : &r->best[x->lan * r->count + row];
            if (known || !p->q.width || p->way.iface < 0)
                continue;
            mcf_route_entry *e = &out[count++];
            *e = describe(r, NULL, p);
            e->six = 1;
            e->network6 = net;
            e->bits6 = x->bits6;
            e->direct = own;
            if (!own)
                e->via6 = t->ifaces[p->next].address6;
        }
    for (int i = 0; manual && i < r->manual->count; i++) {
        const mcf_manual_route *m = &r->manual->list[i];
        if (m->device == device && m->six)
            out[count++] = (mcf_route_entry){.six = 1, .network6 = m->network6, .bits6 = m->bits6, .via6 = m->via6, .hops = -1,
                                             .manual = 1, .way = {mcf_topology_toward6(t, device, &m->via6), 0}, .unusable = leaves_at(r, m) < 0};
    }
    for (int i = 0; i < t->iface_count && t->devices[device].type == MCF_TEST; i++)
        if (t->ifaces[i].device == device && t->ifaces[i].link >= 0 && !mcf_ip6_is_none(&t->ifaces[i].gateway6))
            out[count++] = (mcf_route_entry){.six = 1, .via6 = t->ifaces[i].gateway6, .way = {i, 0}, .hops = -1};
    qsort(out, (size_t)count, sizeof *out, compare_routes6);
    return count;
}

/* --- Filling in manual routes --------------------------------------------------- */

int mcf_routing_fill(const mcf_topology *t, mcf_manual_routes *out)
{
    mcf_topology *found = malloc(sizeof *found);
    mcf_route_entry *row = malloc(MCF_ROUTE_ROWS * sizeof *row);
    if (found) {
        *found = *t;
        found->routing = MCF_BY_HOPS;
    }
    mcf_routing *r = found && row ? mcf_routing_new(found, NULL, NULL) : NULL, *r6 = r ? mcf_routing_new6(found, NULL, NULL) : NULL;
    int ok = r6 != NULL;
    out->count = 0;
    for (int d = 0; r6 && d < t->device_count; d++) {
        int count = t->devices[d].type == MCF_ROUTER ? mcf_routing_list(r, d, row) : 0;
        count += t->devices[d].type == MCF_ROUTER ? mcf_routing_list6(r6, d, row + count) : 0;
        for (int i = 0; i < count; i++) {
            if (row[i].direct || row[i].way.iface < 0)
                continue;
            if (out->count == MCF_MAX_ROUTES)
                ok = 0;
            else
                out->list[out->count++] = (mcf_manual_route){d, row[i].network, row[i].mask, row[i].way.via,
                                                             row[i].six, row[i].network6, row[i].via6, row[i].bits6};
        }
    }
    mcf_routing_free(r);
    mcf_routing_free(r6);
    free(found);
    free(row);
    return ok;
}
