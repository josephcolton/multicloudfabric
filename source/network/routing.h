/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_ROUTING_H
#define MCF_ROUTING_H

#include <stdint.h>

#include "topology/topology.h"

/*
 * Works out which way each router sends packets, given which links are cut.
 * The topology's routing= says which way is best: the one with the fewest
 * routers, the least delay, or the widest narrowest link. The fewest routers
 * decide between equals. Settings of a running link do not matter: only those of
 * the topology do.
 * With routing=manual, routers know only their own networks and the routes in 'manual', of
 * which the one to the smallest network that fits counts.
 */
typedef struct mcf_routing mcf_routing;
typedef struct {
    int iface;    /* where to send the packet, or -1 if there is no way */
    uint32_t via; /* whose MAC address to send it to */
} mcf_route;

/* cut: for each link, whether nothing can pass; or NULL if all are whole. 'manual' can be
 * changed later, which has an effect at once. */
mcf_routing *mcf_routing_new(const mcf_topology *t, const uint8_t *cut, const mcf_manual_routes *manual);
/* The same for IPv6, among the interfaces that have such an address. */
mcf_routing *mcf_routing_new6(const mcf_topology *t, const uint8_t *cut, const mcf_manual_routes *manual);
void mcf_routing_free(mcf_routing *r);
/* The way from a router, backbone or test host to an address in the lab. */
mcf_route mcf_routing_find(const mcf_routing *r, int device, uint32_t ip);
/* Whether an address is on a network of the lab, even if there is no way to it now. */
int mcf_routing_known(const mcf_routing *r, uint32_t ip);
int mcf_routing_known6(const mcf_routing *r, const mcf_ip6 *ip);
/* The nearest router with internet access, or -1. If that is another router,
 * 'way' is the way there. */
int mcf_routing_exit(const mcf_routing *r, int device, mcf_route *way);

/* Fills in the routes that would be found by the fewest hops, as if somebody had set them.
 * Returns 0 if there is no memory or room for them. */
int mcf_routing_fill(const mcf_topology *t, mcf_manual_routes *out);

/* A row of a routing table. */
typedef struct {
    uint32_t network, mask; /* both 0: everything else */
    mcf_route way;          /* no interface: straight to the internet */
    int direct;             /* it is on this network, so there is no next router */
    int hops;               /* routers after this one, or -1 if it cannot know */
    uint64_t delay_us, bandwidth_bps; /* if routes are chosen by it; 0 bandwidth is unlimited */
    int six;              /* it is for IPv6, and these count instead */
    mcf_ip6 network6, via6;
    int bits6;            /* 0: everything else */
    int manual, unusable; /* somebody has set it; and its interface is cut off, so it does not count */
} mcf_route_entry;
enum { MCF_ROUTE_ROWS = 2 * (MCF_MAX_IFACES + 1) + MCF_MAX_ROUTES };
/* Lists where a device sends packets, up to that many rows. */
int mcf_routing_list(const mcf_routing *r, int device, mcf_route_entry *out);

/* These need routes from mcf_routing_new6. */
typedef struct {
    int iface; /* where to send the packet, or -1 if there is no way */
    mcf_ip6 via; /* whose MAC address to send it to */
} mcf_route6;
mcf_route6 mcf_routing_find6(const mcf_routing *r, int device, const mcf_ip6 *ip);
int mcf_routing_list6(const mcf_routing *r, int device, mcf_route_entry *out);

#endif
