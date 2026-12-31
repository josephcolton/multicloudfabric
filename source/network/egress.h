/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_EGRESS_H
#define MCF_EGRESS_H

#include <stddef.h>
#include <stdint.h>

#include "topology/topology.h"

/*
 * What traffic costs, as clouds charge for it. Each interface can have a list of
 * rules for the IP packets that leave there. As in a firewall, the first one that fits
 * counts, and "default" fits all that are left. What fits none is free.
 */
typedef struct mcf_book mcf_book;

typedef struct {
    mcf_egress set;
    uint64_t bytes; /* of whole IP packets */
    double cost;
} mcf_egress_status;

/* Finds the addresses of a device or interface, with those of IPv4 as in mcf_ip6_from_ip(). Returns how many there are now. */
typedef int (*mcf_egress_find)(void *context, const char *name, mcf_ip6 out[MCF_RULE_ADDRESSES]);

mcf_book *mcf_book_new(const mcf_topology *t, mcf_egress_find find, void *context);
void mcf_book_free(mcf_book *b);
/* The interface sends an IP packet, which begins after the Ethernet header of 'frame'. */
void mcf_book_add(mcf_book *b, int iface, const uint8_t *frame, size_t length);
void mcf_book_refresh(mcf_book *b); /* the addresses of VMs may have changed */

/* Changes the price of a rule, or adds one before the default. Returns what is wrong, or NULL. */
const char *mcf_book_set(mcf_book *b, const mcf_egress *rule);
const char *mcf_book_remove(mcf_book *b, int iface, const char *to);
void mcf_book_clear(mcf_book *b); /* counts from 0 again */
int mcf_book_rule(const mcf_book *b, int i, mcf_egress_status *out); /* 0 if there are no more */
/* What has left an interface cost, or -1 if it has no rules. */
/* The same for a cloud: from a region, by its number, to another, itself, or the internet,
 * which is region_count. */
void mcf_book_add_region(mcf_book *b, int from, int to, const uint8_t *frame, size_t length);
typedef struct { int priced; double price, cost; uint64_t bytes; } mcf_region_cost;
mcf_region_cost *mcf_book_region(mcf_book *b, int from, int to); /* its price can be changed */

double mcf_book_cost(const mcf_book *b, int iface);

#endif
