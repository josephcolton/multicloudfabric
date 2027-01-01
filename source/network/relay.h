/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MCF_RELAY_H
#define MCF_RELAY_H

#include <stddef.h>
#include <stdint.h>

#include "topology/topology.h"

/*
 * Port forwarding on test hosts. What comes to a port is sent on to a port of another
 * device, and the answers go back the same way. As with the port forwarding of Linux,
 * the packets themselves are passed on, with other addresses: the destination sees the
 * test host as the sender, and a TCP connection is one, from end to end. What comes by
 * IPv4 goes on by IPv4, and what comes by IPv6 by IPv6.
 */
typedef struct mcf_relay mcf_relay;

typedef struct {
    mcf_forward set;
    int on, connections; /* connections: that were used lately */
    uint64_t packets, bytes; /* passed on, both ways; whole Ethernet frames */
    const char *note; /* what is wrong, or "" */
} mcf_forward_status;

/* An IPv4 or IPv6 address in the network. Returns 0 if there is none. */
typedef int (*mcf_relay_find)(void *context, const char *name, int six, mcf_ip6 *out);

mcf_relay *mcf_relay_new(const mcf_topology *t, mcf_relay_find find, void *context);
void mcf_relay_free(mcf_relay *r);
void mcf_relay_tick(mcf_relay *r, int64_t now); /* a few times a second */

/* These return what is wrong, or NULL. A rule replaces one for the same port. */
const char *mcf_relay_add(mcf_relay *r, const mcf_forward *rule);
/* The name is like "tcp/8080". */
int mcf_relay_has(const mcf_relay *r, int device, const char *name);
const char *mcf_relay_switch(mcf_relay *r, int device, const char *name, int on);
const char *mcf_relay_remove(mcf_relay *r, int device, const char *name);
int mcf_relay_rule(const mcf_relay *r, int i, int64_t now, mcf_forward_status *out); /* 0 if there are no more */

/* An IPv4 or IPv6 packet to a test host, checked, with 'l4' where the part after its IP header
 * begins. If it is to be passed on, it is changed for that, and this returns 1. */
int mcf_relay_take(mcf_relay *r, int device, uint8_t *p, size_t n, size_t l4, int64_t now);

#endif
