/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_ROUTING_H
#define MCF_ROUTING_H

#include <stdint.h>

#include "topology/topology.h"

/*
 * Works out which way each router sends packets, once, when a network starts.
 * The topology's routing= says which way is best: the one with the fewest
 * routers, the least delay, or the widest narrowest link. The fewest routers
 * decide between equals. Changing a running link changes no routes.
 */
typedef struct mcf_routing mcf_routing;
typedef struct {
    int iface;    /* where to send the packet, or -1 if there is no way */
    uint32_t via; /* whose MAC address to send it to */
} mcf_route;

mcf_routing *mcf_routing_new(const mcf_topology *t);
void mcf_routing_free(mcf_routing *r);
/* The way from a router, backbone or echo host to an address in the lab. */
mcf_route mcf_routing_find(const mcf_routing *r, int device, uint32_t ip);
/* The nearest router with internet access, or -1. If that is another router,
 * 'way' is the way there. */
int mcf_routing_exit(const mcf_routing *r, int device, mcf_route *way);

/* A row of a routing table. */
typedef struct {
    uint32_t network, mask; /* both 0: everything else */
    mcf_route way;          /* no interface: straight to the internet */
    int direct;             /* it is on this network, so there is no next router */
    int hops;               /* routers after this one, or -1 if it cannot know */
    uint64_t delay_us, bandwidth_bps; /* if routes are chosen by it; 0 bandwidth is unlimited */
} mcf_route_entry;
/* Lists where a device sends packets, up to iface_count + 1 rows. */
int mcf_routing_list(const mcf_routing *r, int device, mcf_route_entry *out);

#endif
