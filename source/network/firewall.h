/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_FIREWALL_H
#define MCF_FIREWALL_H

#include <stddef.h>
#include <stdint.h>

#include "topology/topology.h"

/*
 * What routers let through, of IPv4 and IPv6. Each has a list of rules for the packets that come to it,
 * of which the first one that fits counts, and one verdict for all others. It remembers what
 * it let through, so answers to that pass as well, and so do messages about its errors.
 */
typedef struct mcf_firewall mcf_firewall;

enum { MCF_RULE_ADDRESSES = 64 };
typedef struct {
    /* Finds the addresses of a device or interface, with those of IPv4 as in mcf_ip6_from_ip().
     * Returns how many there are now. */
    int (*find)(void *context, const char *name, mcf_ip6 out[MCF_RULE_ADDRESSES]);
    int (*in_lab)(void *context, const mcf_ip6 *ip); /* or else it is in the internet */
    void *context;
} mcf_firewall_callbacks;

mcf_firewall *mcf_firewall_new(const mcf_topology *t, const mcf_firewall_callbacks *callbacks);
void mcf_firewall_free(mcf_firewall *w);
void mcf_firewall_refresh(mcf_firewall *w); /* the addresses of VMs may have changed */

/* What to do with a checked IP packet, behind an Ethernet header, that came to a router. */
mcf_verdict mcf_firewall_judge(mcf_firewall *w, int router, const uint8_t *p, size_t n, int64_t now_ms);
/* The router itself sends this, so the answer may come in. */
void mcf_firewall_sent(mcf_firewall *w, int router, const uint8_t *p, size_t n, int64_t now_ms);

/* Rules are numbered from 1 for each router. A change counts at once, also for connections that
 * passed before. These return what is wrong, or NULL. */
const char *mcf_firewall_add(mcf_firewall *w, const mcf_rule *rule, int at); /* 0: behind the others */
const char *mcf_firewall_change(mcf_firewall *w, const mcf_rule *rule, int at);
const char *mcf_firewall_remove(mcf_firewall *w, int router, int at);
const char *mcf_firewall_move(mcf_firewall *w, int router, int from, int to);
void mcf_firewall_otherwise(mcf_firewall *w, int router, mcf_verdict verdict);

typedef struct { mcf_rule set; uint64_t packets; } mcf_rule_status;
int mcf_firewall_rule(const mcf_firewall *w, int router, int at, mcf_rule_status *out); /* 0 if there is none */
mcf_verdict mcf_firewall_rest(const mcf_firewall *w, int router, uint64_t *packets); /* what fits no rule */

#endif
