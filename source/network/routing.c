/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "network/routing.h"

#include <stdlib.h>

/* A cost is a delay in microseconds times HOP, plus the number of hops. By hop
 * count the delay is left out. By latency, hops only decide between equals. */
enum { HOP = 1024 };
#define NO_WAY UINT64_MAX

typedef struct { uint64_t cost; mcf_route way; } path;

struct mcf_routing {
    const mcf_topology *t;
    int count, *number;  /* routers, and each device's row below, or -1 */
    path *between;       /* [from][to], of routers */
    path *to_lan;        /* [from][lan], where a LAN is known by mcf_iface.lan */
    int exits[MCF_MAX_DEVICES]; /* by row */
};

static int usable(const mcf_topology *t, int i)
{
    const mcf_iface *x = &t->ifaces[i];
    return x->address && x->link >= 0 && t->devices[x->device].type == MCF_ROUTER;
}

/* The one-way delay from an interface to all others on its LAN. A LAN has no
 * loops, so there is only one way to each. */
static void delays(const mcf_topology *t, int from, uint64_t *delay, int *todo)
{
    int count = 1;
    todo[0] = from;
    delay[from] = 0;
    while (count) {
        int out = todo[--count], in = mcf_topology_peer(t, out);
        if (in < 0)
            continue;
        delay[in] = delay[out] + t->links[t->ifaces[out].link].settings.delay_us;
        if (!mcf_is_switch(t, t->ifaces[in].device))
            continue;
        for (int i = 0; i < t->iface_count; i++)
            if (i != in && t->ifaces[i].device == t->ifaces[in].device) {
                delay[i] = delay[in];
                todo[count++] = i;
            }
    }
}

static int connect_neighbors(mcf_routing *r)
{
    const mcf_topology *t = r->t;
    size_t n = (size_t)t->iface_count + 1;
    uint64_t *delay = calloc(n, sizeof *delay);
    int *todo = calloc(n, sizeof *todo);
    for (int i = 0; delay && todo && i < t->iface_count; i++) {
        if (!usable(t, i))
            continue;
        if (t->by_latency)
            delays(t, i, delay, todo);
        for (int k = 0; k < t->iface_count; k++) {
            const mcf_iface *a = &t->ifaces[i], *b = &t->ifaces[k];
            if (!usable(t, k) || a->lan != b->lan || a->device == b->device)
                continue;
            path *p = &r->between[r->number[a->device] * r->count + r->number[b->device]];
            uint64_t cost = delay[k] * HOP + 1;
            if (cost < p->cost)
                *p = (path){cost, {i, b->address}};
        }
    }
    int ok = delay && todo;
    free(delay);
    free(todo);
    return ok;
}

mcf_routing *mcf_routing_new(const mcf_topology *t)
{
    mcf_routing *r = calloc(1, sizeof *r);
    if (!r)
        return NULL;
    r->t = t;
    r->number = calloc((size_t)t->device_count + 1, sizeof *r->number);
    for (int d = 0; r->number && d < t->device_count; d++)
        r->number[d] = t->devices[d].type == MCF_ROUTER ? r->count++ : -1;
    int n = r->count;
    size_t cells = (size_t)n * (size_t)n, lans = (size_t)n * (size_t)t->iface_count;
    r->between = malloc((cells + 1) * sizeof *r->between);
    r->to_lan = malloc((lans + 1) * sizeof *r->to_lan);
    if (!r->number || !r->between || !r->to_lan)
        goto fail;
    for (size_t i = 0; i < cells; i++)
        r->between[i] = (path){NO_WAY, {-1, 0}};
    for (size_t i = 0; i < lans; i++)
        r->to_lan[i] = (path){NO_WAY, {-1, 0}};
    for (int a = 0; a < n; a++)
        r->between[a * n + a].cost = 0;
    if (!connect_neighbors(r))
        goto fail;

    /* Floyd-Warshall: allow one more router along the way each time. */
    for (int k = 0; k < n; k++)
        for (int a = 0; a < n; a++) {
            const path *first = &r->between[a * n + k];
            for (int b = 0; first->cost != NO_WAY && b < n; b++) {
                const path *rest = &r->between[k * n + b];
                path *p = &r->between[a * n + b];
                if (rest->cost != NO_WAY && first->cost + rest->cost < p->cost)
                    *p = (path){first->cost + rest->cost, first->way};
            }
        }
    for (int a = 0; a < n; a++) {
        uint64_t nearest = NO_WAY;
        r->exits[a] = -1;
        for (int i = 0; i < t->iface_count; i++) {
            const mcf_iface *x = &t->ifaces[i];
            if (r->number[x->device] < 0)
                continue;
            const path *p = &r->between[a * n + r->number[x->device]];
            if (x->nat && p->cost < nearest) {
                nearest = p->cost;
                r->exits[a] = x->device;
            }
            if (!usable(t, i) || p->cost == NO_WAY)
                continue;
            /* The router's own link to the LAN counts too. */
            uint64_t cost = p->cost + (t->by_latency ? t->links[x->link].settings.delay_us * HOP : 0);
            path *lan = &r->to_lan[a * t->iface_count + x->lan];
            if (cost < lan->cost)
                *lan = (path){cost, p->way};
        }
    }
    return r;
fail:
    mcf_routing_free(r);
    return NULL;
}

void mcf_routing_free(mcf_routing *r)
{
    if (!r)
        return;
    free(r->number);
    free(r->between);
    free(r->to_lan);
    free(r);
}

mcf_route mcf_routing_find(const mcf_routing *r, int device, uint32_t ip)
{
    const mcf_topology *t = r->t;
    mcf_route none = {-1, 0};
    int lan = -1;
    for (int i = 0; i < t->iface_count; i++) {
        const mcf_iface *x = &t->ifaces[i];
        if (x->link < 0 || !x->address || (x->address ^ ip) & x->mask)
            continue;
        if (x->device == device)
            return (mcf_route){i, ip};
        if (lan < 0 && t->devices[x->device].type == MCF_ROUTER)
            lan = x->lan;
    }
    if (t->devices[device].type == MCF_ECHO) {
        for (int i = 0; i < t->iface_count; i++)
            if (t->ifaces[i].device == device && t->ifaces[i].link >= 0 && t->ifaces[i].gateway)
                return (mcf_route){i, t->ifaces[i].gateway};
        return none;
    }
    return lan < 0 || r->number[device] < 0 ? none : r->to_lan[r->number[device] * t->iface_count + lan].way;
}

int mcf_routing_exit(const mcf_routing *r, int device, mcf_route *way)
{
    int row = r->number[device], out = row < 0 ? -1 : r->exits[row];
    if (out >= 0)
        *way = r->between[row * r->count + r->number[out]].way;
    return out;
}
