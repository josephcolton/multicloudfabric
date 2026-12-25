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

enum { MCF_EGRESS_ADDRESSES = 8 };
/* Finds the addresses of a device or interface. Returns how many there are now. */
typedef int (*mcf_egress_find)(void *context, const char *name, uint32_t out[MCF_EGRESS_ADDRESSES]);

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
double mcf_book_cost(const mcf_book *b, int iface);

#endif
